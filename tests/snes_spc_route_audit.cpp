// FF4 / FF5 INDIVIDUAL `.spc` vs ROM ROUTE AUDIT (2026-11-08, the user's "FF5 SPCs are playing low pitched
// compared to when the music is loaded from a ROM. FF4 is playing with wrong samples").
//
// For every snapshot in FF4SNES/ and FF5SNES/ this pairs the song with its ROM-route twin and compares,
// NOTE BY NOTE, what the two routes actually play:
//   * which sample the note resolves to (the source BRR's byte length + loop offset: route-independent
//     content facts), and
//   * the sounding pitch in cents relative to the sample's own recorded rate
//     (100*(key - unityKey) + fineTuneCents + 1200*log2(44100 / storedRateHz) -- `AkaoBank::pitchFor`'s law
//     with the bank's own PCM density folded in).
// The ROM route is the reference the user hears as correct. The banks and conversions are the ones the
// shell's open paths build (`openFf4Spc`, `openSpcBytes`' V3 branch, `openSnesSong`'s FF4/FF5 routes), so a
// difference here is a difference the user hears.
//
// It also replays the shell's `.spc` routing order (V4, N-SPC, Suzuki, SD2, FF5, FF4) over every file and
// reports which family each snapshot lands in, so a misroute is visible as a count.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/akao_snes_v3_rom.h"
#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/codec/snes/suzuki_spc.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/loop_alignment.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#ifndef AKSEQ_FF4_DIR
#define AKSEQ_FF4_DIR "FF4SNES"
#endif
#ifndef AKSEQ_FF5_DIR
#define AKSEQ_FF5_DIR "FF5SNES"
#endif

namespace fs = std::filesystem;
namespace snes = akseq::codec::snes;
using akseq::codec::akao::Sequence;
using akseq::play::AkaoBank;

namespace {

std::vector<std::uint8_t> readAll(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::vector<fs::path> spcFiles(const char* dir) {
  std::vector<fs::path> out;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (entry.is_regular_file() && entry.path().extension() == ".spc") out.push_back(entry.path());
  }
  std::sort(out.begin(), out.end());
  return out;
}

fs::path firstWithExtension(const char* dir, const char* ext) {
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (entry.is_regular_file() && entry.path().extension() == ext) return entry.path();
  }
  return {};
}

// THE SHELL'S `.spc` ROUTING ORDER, reduced to the family name (ui/shell.cpp `openSpcBytes`).
std::string routeFor(const std::vector<std::uint8_t>& bytes) {
  const auto spc = snes::loadSpc(bytes);
  if (!spc.ok()) return "unreadable";
  const auto v4 = snes::probeFf6SpcAram(spc.value.aram);
  if (v4.isFf6) return "v4";
  if (v4.driverAramBase != 0) return "v4-refused";
  const auto nin = snes::probeNinSpcSpc(spc.value.aram);
  if (nin.isNinSpc) return "ninspc";
  const auto suz = snes::probeSuzukiSpc(spc.value.aram);
  if (suz.isSuzuki) return "suzuki";
  const auto sd2 = snes::probeSd2Spc(spc.value);
  if (sd2.isSd2) return "sd2";
  if (sd2.isUnsupportedV3Minor) return "v3-refused";
  const auto ff5 = snes::probeFf5Spc(spc.value);
  if (ff5.isFf5) return "ff5";
  if (ff5.looksLikeFf4Header) return "ff4";
  return "refused";
}

struct PlayedNote {
  int track = 0;
  int key = -1;
  int program = -1;
};

// Every note with the program in force when it sounds (0xA1 ProgramChange is the converter's program
// event; a note before any program change keeps -1 and is skipped by the comparison).
std::vector<PlayedNote> playedNotes(const Sequence& seq) {
  std::vector<PlayedNote> out;
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    int program = -1;
    for (const auto& e : seq.tracks[t].events) {
      if (e.opcode == 0xA1) program = e.raw[0];
      if (e.key >= 0 && e.category == akseq::codec::akao::Category::Note) {
        out.push_back(PlayedNote{static_cast<int>(t), e.key, program});
      }
    }
  }
  return out;
}

double soundingCents(const AkaoBank& bank, std::size_t art, int key) {
  const auto& a = bank.articulations[std::min(art, bank.articulations.size() - 1)];
  const double rate = a.storedRateHz > 0 ? static_cast<double>(a.storedRateHz) : 44100.0;
  return 100.0 * (key - a.unityKey) + a.fineTuneCents + 1200.0 * std::log2(44100.0 / rate);
}

struct Compare {
  std::size_t notes = 0;
  std::size_t keyMismatch = 0;
  std::size_t sampleMismatch = 0;
  // A RESIDENT slot (program 0..7) whose cartridge-library row differs from the snapshot's own DIR sample.
  // FF5's 127/214 play slots 5/6, which every FF5 snapshot's directory names as 18-byte (two-block) resident
  // samples at $48D8/$48EA, while the ROM route's recorded slot map names a 4500-byte library row. The .spc
  // side is the hardware's sample, so this is a ROM-route note, not an .spc defect.
  std::size_t residentSampleNotes = 0;
  // A program NEITHER route's map names: both sides resolve it through the FF7 driver's own
  // `program % articulationCount()` fallback, and the two banks' row counts differ by construction
  // (the ROM side carries the whole library behind the song's rows), so the fallbacks were never a
  // route-parity fact. Counted separately since the multi-zone rows changed the counts (and thereby
  // which row each fallback lands on); the song's NAMED programs remain the compared contract.
  std::size_t fallbackProgramNotes = 0;
  std::size_t pitchOff = 0;  // |delta| > 10 cents
  double worstCents = 0.0;
  double sumCents = 0.0;
  std::string firstIssue;
};

Compare compareRoutes(const Sequence& romSeq, const AkaoBank& romBank, const Sequence& spcSeq,
                      const AkaoBank& spcBank, bool residentIsNote = false) {
  Compare c;
  const auto a = playedNotes(romSeq);
  const auto b = playedNotes(spcSeq);
  // Pair per track, in order.
  std::map<int, std::vector<PlayedNote>> byTrackA, byTrackB;
  for (const auto& n : a) byTrackA[n.track].push_back(n);
  for (const auto& n : b) byTrackB[n.track].push_back(n);
  for (const auto& [track, notesA] : byTrackA) {
    const auto& notesB = byTrackB[track];
    const std::size_t count = std::min(notesA.size(), notesB.size());
    for (std::size_t i = 0; i < count; ++i) {
      const PlayedNote& x = notesA[i];
      const PlayedNote& y = notesB[i];
      if (x.program < 0 || y.program < 0) continue;
      ++c.notes;
      if (x.key != y.key) {
        ++c.keyMismatch;
        if (c.firstIssue.empty()) {
          c.firstIssue = "track " + std::to_string(track) + " note " + std::to_string(i) + ": key rom " +
                         std::to_string(x.key) + " spc " + std::to_string(y.key);
        }
        continue;
      }
      const std::size_t artA = romBank.articulationForProgram(x.program);
      const std::size_t artB = spcBank.articulationForProgram(y.program);
      const auto named = [](const AkaoBank& bank, int program) {
        return !bank.programMap.empty() && program >= 0 &&
               static_cast<std::size_t>(program) < bank.programMap.size() &&
               bank.programMap[static_cast<std::size_t>(program)] >= 0;
      };
      if (!named(romBank, x.program) || !named(spcBank, y.program)) {
        ++c.fallbackProgramNotes;
        continue;
      }
      const auto& ra = romBank.articulations[std::min(artA, romBank.articulations.size() - 1)];
      const auto& rb = spcBank.articulations[std::min(artB, spcBank.articulations.size() - 1)];
      // THE MULTI-ZONE NOISE ROWS (docs/172 section 6): a zoned row's sample is the appended zone
      // recording on BOTH routes (the install clears its captured-BRR identity fields by contract),
      // so the brr proxy below cannot describe it. Two zoned rows match; one zoned and one not is a
      // genuine route divergence and still counts.
      const bool zoneA = romBank.noiseSplitIndexForArticulation(artA) >= 0;
      const bool zoneB = spcBank.noiseSplitIndexForArticulation(artB) >= 0;
      if (zoneA && zoneB) {
        // Same appended recording: fall through to the pitch compare, which is the audible fact.
      } else if (zoneA != zoneB) {
        if (residentIsNote && y.program >= 0 && y.program < 8) {
          // A RESIDENT slot where one route zoned and the other did not: the same route divergence
          // the resident rule below documents, so it counts there rather than as a hard mismatch.
          ++c.residentSampleNotes;
          continue;
        }
        ++c.sampleMismatch;
        if (c.firstIssue.empty()) {
          char line[256];
          std::snprintf(line, sizeof line,
                        "track %d note %zu: SAMPLE rom prog %d %s, spc prog %d %s", track, i, x.program,
                        zoneA ? "zone-row" : "captured row", y.program, zoneB ? "zone-row" : "captured row");
          c.firstIssue = line;
        }
        continue;
      }
      // SAME SAMPLE = same BRR length and loop offset, allowing ONE 9-byte block: the cartridge builders
      // count the payload without the END block the snapshot walk includes (FF5: 8055 vs 8064 bytes).
      const auto near9 = [](std::uint32_t p, std::uint32_t q) { return (p > q ? p - q : q - p) <= 9u; };
      if (!near9(ra.sourceBrrBytes, rb.sourceBrrBytes) || !near9(ra.sourceBrrLoop, rb.sourceBrrLoop)) {
        if (residentIsNote && y.program >= 0 && y.program < 8) {
          ++c.residentSampleNotes;
          continue;
        }
        ++c.sampleMismatch;
        if (c.firstIssue.empty()) {
          char line[256];
          std::snprintf(line, sizeof line,
                        "track %d note %zu: SAMPLE rom prog %d brr %u/%u, spc prog %d brr %u/%u", track, i,
                        x.program, ra.sourceBrrBytes, ra.sourceBrrLoop, y.program, rb.sourceBrrBytes,
                        rb.sourceBrrLoop);
          c.firstIssue = line;
        }
        continue;
      }
      const double d = soundingCents(spcBank, artB, y.key) - soundingCents(romBank, artA, x.key);
      c.sumCents += d;
      if (std::fabs(d) > std::fabs(c.worstCents)) c.worstCents = d;
      if (std::fabs(d) > 10.0) {
        ++c.pitchOff;
        if (c.firstIssue.empty()) {
          char line[320];
          std::snprintf(line, sizeof line,
                        "track %d note %zu key %d: PITCH spc-rom %+.1f c (rom unity %d fine %d rate %u; spc "
                        "unity %d fine %d rate %u)",
                        track, i, x.key, d, ra.unityKey, ra.fineTuneCents, ra.storedRateHz, rb.unityKey,
                        rb.fineTuneCents, rb.storedRateHz);
          c.firstIssue = line;
        }
      }
    }
  }
  return c;
}

std::string lower(std::string s) {
  for (auto& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return s;
}

// "216 The Decisive Battle.spc" names ROM song "The Decisive Battle": the title is the stem after the
// track number, compared WHOLE (a substring test paired "214 The Prelude of Empty Skies" with "The Prelude").
bool fileIsSong(const fs::path& file, const std::string& title) {
  const std::string stem = file.stem().string();
  const std::size_t space = stem.find(' ');
  return space != std::string::npos && lower(stem.substr(space + 1)) == lower(title);
}

void writeWav(const fs::path& path, const std::vector<std::int16_t>& pcm, std::uint32_t rate) {
  std::ofstream out(path, std::ios::binary);
  const std::uint32_t dataSize = static_cast<std::uint32_t>(pcm.size() * 2);
  auto u32 = [&](std::uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
  auto u16 = [&](std::uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
  out.write("RIFF", 4);
  u32(36 + dataSize);
  out.write("WAVEfmt ", 8);
  u32(16);
  u16(1);
  u16(2);
  u32(rate);
  u32(rate * 4);
  u16(4);
  u16(16);
  out.write("data", 4);
  u32(dataSize);
  out.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(dataSize));
}

void renderSolo(const Sequence& seq, std::shared_ptr<const AkaoBank> bank, int track, const fs::path& out,
                int seconds = 20, bool ff5DepthRamp = false) {
  // track < 0 renders the FULL mix (nothing muted).
  akseq::play::PlayerOptions options;
  options.sampleRate = 44100;
  options.loop = true;
  // AKSEQ_NO_STREAM=1 renders the bank's rows WITHOUT the per-frame streamed-sample animation, so the
  // animation's audible contribution can be measured against the same render with it on. The bank copy is
  // deliberate: the animator reads `AkaoBank::streamedSamples` from the bank the Player is given.
#ifdef _MSC_VER
#pragma warning(suppress : 4996)
#endif
  const char* noStream = std::getenv("AKSEQ_NO_STREAM");
  if (noStream != nullptr && noStream[0] == '1' && !bank->streamedSamples.empty()) {
    AkaoBank copy = *bank;
    copy.streamedSamples.clear();
    options.bank = std::make_shared<const AkaoBank>(std::move(copy));
  } else {
    options.bank = std::move(bank);
  }
  // AKSEQ_REF_UNITY=<key> retunes the REFERENCE-RECORDING rows -- the ones `replaceStreamedRowWithReferenceLoop`
  // points at the appended long loop (`sourceBrrBytes == 0`, stored at 44.1 kHz, loop at the row start) -- so
  // one render can ask "what does the user's recording sound like when the song's typical note plays it at the
  // recording's own pitch instead of the seed's pitch mapping". Probe only; the shipped bank keeps the
  // cartridge-faithful tuning the transcoder derived.
#ifdef _MSC_VER
#pragma warning(suppress : 4996)
#endif
  const char* refUnity = std::getenv("AKSEQ_REF_UNITY");
  if (refUnity != nullptr && refUnity[0] != '\0') {
    AkaoBank copy = *options.bank;
    int tuned = 0;
    for (auto& art : copy.articulations) {
      if (art.sourceBrrBytes == 0 && art.storedRateHz == 44100 && art.spuLoop == art.spuStart) {
        art.unityKey = std::atoi(refUnity);
        art.fineTuneCents = 0;
        ++tuned;
      }
    }
    options.bank = std::make_shared<const AkaoBank>(std::move(copy));
    std::printf("AKSEQ_REF_UNITY: retuned %d reference-recording row(s) to unity %d\n", tuned,
                std::atoi(refUnity));
  }
  options.snesAdditivePitchSlide = true;
  options.snesPitchModulation = true;
  // THE FF5-CLASS DRIVER'S VIBRATO DEPTH RAMP (docs/175 WP-D): the ff5 routes pass true so the
  // oracle A/B renders through the same law the app plays. ff4/ff6/ct keep the instant depth.
  options.ff5VibratoDepthRamp = ff5DepthRamp;
  // AKSEQ_DRY=1 renders with the S-DSP echo and the PS1 reverb both off, so (wet render - dry render) IS the
  // echo's contribution: the instrument for the echo-calibration audit.
  Sequence rendered = seq;
#ifdef _MSC_VER
#pragma warning(suppress : 4996)
#endif
  const char* dry = std::getenv("AKSEQ_DRY");
  if (dry != nullptr && dry[0] == '1') {
    rendered.snesEcho.present = false;
    options.reverbWetPercent = 0;
  }
  akseq::play::Player player(rendered, options);
  player.setMutedTracks(track < 0 ? 0u : ~(std::uint64_t{1} << track));
  const std::size_t frames = static_cast<std::size_t>(44100) * 2 * static_cast<std::size_t>(seconds);
  std::vector<std::int16_t> pcm(frames);
  player.render(pcm.data(), frames / 2);
  writeWav(out, pcm, 44100);
}

// `wav ff4|ff5 <spc> <track> <outdir>`: the soloed track through BOTH routes, for the spcplay oracle A/B.
int wavMode(const std::string& game, const fs::path& spcPath, int track, const fs::path& outDir,
            int seconds = 20) {
  const auto bytes = readAll(spcPath);
  const std::string stem = spcPath.stem().string();
  if (game == "ff4") {
    const auto rom = readAll(firstWithExtension(AKSEQ_FF4_DIR, ".sfc"));
    auto spcBank = akseq::play::buildFf4SpcBankForImport(bytes, nullptr);
    snes::SnesConvertOptions o{};
    o.replaceSoundbank = true;
    auto spcSeq = snes::decodeSpcToFf7(bytes, o);
    if (!spcSeq.ok() || spcBank == nullptr) return 1;
    renderSolo(spcSeq.value, spcBank, track, outDir / (stem + "_spc.wav"));
    auto romBank = akseq::play::buildFf4BankForImport(rom, {}, nullptr);
    const auto songs = snes::listSnesSongs(rom);
    const auto spcNotes = playedNotes(spcSeq.value);
    for (const auto& s : songs) {
      auto romSeq = snes::decodeSnesSongToFf7(rom, s.index, o);
      if (!romSeq.ok()) continue;
      const auto n = playedNotes(romSeq.value);
      if (n.size() != spcNotes.size()) continue;
      bool same = true;
      for (std::size_t i = 0; i < n.size() && same; ++i) same = n[i].key == spcNotes[i].key;
      if (!same) continue;
      renderSolo(romSeq.value, romBank, track, outDir / (stem + "_rom.wav"));
      return 0;
    }
    return 2;
  }
  if (game == "sd2") {
    // SD2 has one route for a lone snapshot: the V3 walk with the SD2 profile and the DIR slot bank.
    auto bank = akseq::play::buildSnesSpcSlotBankForImport(bytes, nullptr);
    snes::Ff5DecodeOptions decodeOpts;
    decodeOpts.profile = snes::AkaoV3Profile::Sd2;
    auto decoded = snes::decodeFf5SpcSong(bytes, decodeOpts);
    if (!decoded.ok() || bank == nullptr) return 7;
    snes::Ff5ConvertOptions opts{};
    opts.useSampleIdsAsPrograms = true;
    auto converted = snes::convertFf5SongToFf7(decoded.value, opts);
    if (!converted.ok()) return 8;
    renderSolo(converted.value, bank, track, outDir / (stem + "_spc.wav"), 20, /*ff5DepthRamp=*/true);
    return 0;
  }
  if (game == "ff6" || game == "ct") {
    // THE FF6/CT SNAPSHOT ROUTE, the docs/175 WP-A oracle A/B path: the V4 slot bank + the FF6
    // snapshot decode, then the same track solo. `ct` takes the same path (the FF6-class V4 walk
    // probes the variant from the snapshot itself).
    auto bank = akseq::play::buildSnesSpcSlotBankForImport(bytes, nullptr);
    const auto parsed = snes::SpcSnapshot::fromBytes(bytes);
    if (!parsed.ok() || bank == nullptr) return 7;
    auto converted = snes::decodeFf6SpcToFf7(parsed.value);
    if (!converted.ok()) return 8;
    std::printf("ff6/ct route: %zu articulations, %zu sample bytes, %zu track(s)\n",
                bank->articulations.size(), bank->samples.size(), converted.value.tracks.size());
    const std::string name = stem + (track >= 0 ? "_trk" + std::to_string(track) : "") + "_spc.wav";
    // TRACK FORENSICS: with `track` >= 0x40, dump that track's event stream instead of rendering --
    // the docs/175 WP-A measurement (which notes, which programs, which durations the blips carry).
    if (track >= 0x40) {
      const std::size_t t = static_cast<std::size_t>(track - 0x40);
      if (t < converted.value.tracks.size()) {
        const auto& tr = converted.value.tracks[t];
        std::printf("track %zu: %zu events, programs", t, tr.events.size());
        std::map<int, int> progs;
        for (const auto& e : tr.events) if (e.opcode == 0xA1) ++progs[e.raw[0]];
        for (const auto& kv : progs) {
          const std::size_t art = bank->articulationForProgram(kv.first);
          std::printf(" %d x%d -> art %zu (unity %d fine %+d loop %u start %u adsr", kv.first,
                      kv.second, art,
                      bank->articulations[art].unityKey,
                      bank->articulations[art].fineTuneCents,
                      bank->articulations[art].spuLoop,
                      bank->articulations[art].spuStart);
          for (std::size_t f = 0; f < 8; ++f)
            std::printf(" %02X", bank->articulations[art].adsrFields[f]);
          // THE STORED PCM'S PEAK: a transcode that came out silent/garbled is visible here.
          const std::uint32_t pat = bank->articulations[art].spuStart - bank->spuDest;
          std::uint32_t pend = bank->spuDest + static_cast<std::uint32_t>(bank->samples.size());
          for (const auto& other : bank->articulations)
            if (other.spuStart > bank->articulations[art].spuStart && other.spuStart < pend)
              pend = other.spuStart;
          int pk = 0;
          if (pat < bank->samples.size() &&
              pend > bank->articulations[art].spuStart) {
            const std::vector<std::int16_t> pcm = akseq::play::decodeSpuAdpcm(
                std::span<const std::uint8_t>(bank->samples.data() + pat,
                                              pend - bank->articulations[art].spuStart));
            for (const auto v : pcm) pk = std::max(pk, std::abs(static_cast<int>(v)));
            // THE LOOP BODY: what the voice repeats after the first pass -- the docs/172-class
            // silent-loop defect shows up as a loud head followed by a silent loop body.
            std::printf(" pcm head:");
            for (std::size_t v = 0; v < pcm.size() && v < 8; ++v) std::printf(" %d", pcm[v]);
            std::printf("  mid:");
            const std::size_t mid = pcm.size() / 2;
            for (std::size_t v = mid; v < pcm.size() && v < mid + 8; ++v) std::printf(" %d", pcm[v]);
            int loopPeak = 0;
            for (std::size_t v = mid; v < pcm.size(); ++v)
              loopPeak = std::max(loopPeak, std::abs(static_cast<int>(pcm[v])));
            std::printf("  loopBodyPeak %d", loopPeak);
            // THE ENCODED BLOCK HEADERS: byte 1 of each 16-byte ADPCM block carries the flags.
            // The user's blip hypothesis: the resident kit was encoded END|MUTE (one-shot),
            // discarding the BRR END|LOOP the driver uploaded.
            std::printf("  adpcmFlags:");
            const std::uint32_t pat2 = bank->articulations[art].spuStart - bank->spuDest;
            std::uint32_t pend2 = bank->spuDest + static_cast<std::uint32_t>(bank->samples.size());
            for (const auto& other : bank->articulations)
              if (other.spuStart > bank->articulations[art].spuStart && other.spuStart < pend2)
                pend2 = other.spuStart;
            for (std::uint32_t b = pat2; b + 16 <= pend2; b += 16)
              std::printf(" %02X", bank->samples[b + 1]);
          }
          std::printf(" pcmPeak %d)", pk);
        }
        std::printf("\n");
        int shown = 0;
        for (const auto& e : tr.events) {
          using Cat = akseq::codec::akao::Category;
          // THE CONTROL EVENTS: volume/pan/noise/echo state the track carries -- a dropped volume
          // law is the WP-A silence suspect now that the bank data is proven healthy.
          if (e.category == Cat::Control && e.opcode != 0xA1) {
            std::printf("  t=%5d CTRL op=%02X op1=%3d sop=%4d\n", e.tick, e.opcode, e.operand,
                        e.signedOperand);
            if (++shown >= 30) break;
          }
          if (e.category == Cat::Note ||
              e.category == Cat::Tie ||
              e.category == Cat::Rest) {
            std::printf("  t=%5d %-4s key=%3d dt=%4d dur=%4d op=%02X\n", e.tick,
                        e.category == Cat::Note ? "NOTE" :
                        e.category == Cat::Tie ? "TIE" : "REST",
                        e.key, e.deltaTime, e.duration, e.opcode);
            if (++shown >= 40) break;
          }
        }
      }
      return 0;
    }
    renderSolo(converted.value, bank, track, outDir / name, seconds);
    return 0;
  }
  // TRACK FORENSICS for ff5 too: `track 0x40+n` dumps track n's slides (0xA4) and notes -- the
  // docs/175 WP-E1 measurement (which sweep, which operand, which base note the slide rides).
  if (track >= 0x40) {
    auto bank = akseq::play::buildSnesSpcSlotBankForImport(bytes, nullptr);
    auto decoded = snes::decodeFf5SpcSong(bytes);
    if (!decoded.ok() || bank == nullptr) return 13;
    snes::Ff5ConvertOptions opts{};
    opts.songSampleIds = decoded.value.sampleIds;
    opts.useSampleIdsAsPrograms = true;
    auto converted = snes::convertFf5SongToFf7(decoded.value, opts);
    if (!converted.ok()) return 14;
    const std::size_t t = static_cast<std::size_t>(track - 0x40);
    if (t < decoded.value.tracks.size()) {
      const auto& dtr = decoded.value.tracks[t];
      std::printf("decoded track %zu: %zu raw $D6 slides\n", t, dtr.pitchSlides.size());
      int ds = 0;
      for (const auto& ps : dtr.pitchSlides) {
        std::printf("  raw $D6 t=%5d len_op=%3d semi=%4d\n", ps.tick, ps.lengthOperand,
                    static_cast<int>(static_cast<std::int8_t>(ps.semitoneOperand)));
        if (++ds >= 2000) break;
      }
      // THE RAW $D7/$D9 TRIPLES (docs/175 WP-D): the LFO operand ORDER question is answered by
      // the bytes themselves -- which position carries the small delay-like value vs the rate.
      int vs = 0;
      for (const auto& ev : dtr.events) {
        if (ev.opcode == 0xD7 || ev.opcode == 0xD9) {
          std::printf("  raw $%02X t=%5d aram=%04X op1=%3d op2=%3d op3=%3d\n", ev.opcode, ev.tick,
                      ev.address, ev.raw[0], ev.raw[1], ev.raw[2]);
          if (++vs >= 2000) break;
        }
      }
    }
    if (t < converted.value.tracks.size()) {
      const auto& tr = converted.value.tracks[t];
      std::printf("track %zu: %zu events\n", t, tr.events.size());
      int shown = 0;
      for (const auto& e : tr.events) {
        using Cat = akseq::codec::akao::Category;
        const bool note = e.category == Cat::Note || e.category == Cat::Tie;
        const bool slide = e.category == Cat::Control && e.opcode == 0xA4;
        // THE VIBRATO EVENTS (docs/175 WP-D): when the vibrato arms and its delay operand, next
        // to the notes it serves -- the delay-law measurement needs exactly this pairing.
        const bool vib = e.category == Cat::Control &&
                         (e.opcode == 0xB4 || e.opcode == 0xB5 || e.opcode == 0xB6);
        if (note || slide || vib) {
          std::printf("  t=%5d %-4s key=%3d dt=%4d dur=%4d op=%02X op1=%3d sop=%4d\n", e.tick,
                      slide ? "SLID" : vib ? (e.opcode == 0xB4 ? "VIBD" : "VIB") :
                                              (e.category == Cat::Note ? "NOTE" : "TIE"),
                      e.key, e.deltaTime, e.duration, e.opcode, e.operand, e.signedOperand);
          if (++shown >= 2000) break;
        }
      }
    }
    return 0;
  }
  const auto rom = readAll(firstWithExtension(AKSEQ_FF5_DIR, ".sfc"));
  for (const auto& song : snes::kFf5RomSongs) {
    const std::string title(song.title);
    if (!fileIsSong(spcPath, title)) continue;
    auto synth = snes::buildFf5SpcFromRom(rom, song);
    if (!synth.ok()) return 3;
    for (int pass = 0; pass < 2; ++pass) {
      const std::vector<std::uint8_t>& image = pass == 0 ? *synth : bytes;
      const std::span<const std::uint8_t> romSpan =
          pass == 0 ? std::span<const std::uint8_t>(rom) : std::span<const std::uint8_t>();
      std::string bankDetail;
      auto bank = akseq::play::akaoSnesBankForImport("ff5", romSpan, image, title.c_str(), &bankDetail);
      if (pass == 0 && bank != nullptr) {
        std::printf("rom pass: streamed samples carried %zu\n", bank->streamedSamples.size());
      }
      if (pass == 0) {
        std::string sd;
        auto sb = akseq::play::buildSnesSpcSlotBankForImport(image, &sd);
        const std::string slotText = sb ? std::to_string(sb->articulations.size()) : sd;
        std::printf("rom pass: image %zu bytes; slot bank %s; prog2 -> art %zu; synth DIR[2] %02X%02X\n",
                    image.size(), slotText.c_str(), bank ? bank->articulationForProgram(2) : std::size_t{0},
                    image[0x100 + 0x1B09], image[0x100 + 0x1B08]);
      }
      if (bank == nullptr || bank->empty()) bank = akseq::play::buildSnesSpcSlotBankForImport(image, nullptr);
      auto decoded = snes::decodeFf5SpcSong(image);
      if (!decoded.ok() || bank == nullptr) return 4;
      snes::Ff5ConvertOptions opts{};
      opts.songSampleIds = decoded.value.sampleIds;
      opts.useSampleIdsAsPrograms = true;
      auto converted = snes::convertFf5SongToFf7(decoded.value, opts);
      if (!converted.ok()) return 5;
      const char* tag = pass == 0 ? "_rom" : "_spc";
      const std::string name = stem + (track >= 0 ? "_trk" + std::to_string(track) : "") + tag + ".wav";
      renderSolo(converted.value, bank, track, outDir / name, seconds, /*ff5DepthRamp=*/true);
    }
    return 0;
  }
  return 6;
}

// `inspect ff5 <spc>`: what the .spc route's slot bank holds for the RESIDENT slots, and what the sequence's
// program changes resolve to -- the 2026-11-08 "short tone samples (the SFX ones) are silent on channels 3/4"
// report. Prints, per DIR slot 0..7: the entry, the BRR payload, the decoded PCM's peak, and the bank row it
// became; then the sequence's distinct programs and the articulation each resolves to.
int inspectMode(const std::string& game, const fs::path& spcPath) {
  const auto bytes = readAll(spcPath);
  if (game != "ff5") return 9;
  auto bank = akseq::play::buildSnesSpcSlotBankForImport(bytes, nullptr);
  if (bank == nullptr) return 10;
  auto decoded = snes::decodeFf5SpcSong(bytes);
  if (!decoded.ok()) return 11;
  snes::Ff5ConvertOptions opts{};
  opts.songSampleIds = decoded.value.sampleIds;
  opts.useSampleIdsAsPrograms = true;
  auto converted = snes::convertFf5SongToFf7(decoded.value, opts);
  if (!converted.ok()) return 12;
  std::printf("bank: %zu articulations, %zu sample bytes, programMap", bank->articulations.size(),
              bank->samples.size());
  for (std::size_t i = 0; i < bank->programMap.size() && i < 18; ++i) {
    std::printf(" %zu->%d", i, bank->programMap[i]);
  }
  std::printf("\n");
  for (std::size_t a = 0; a < bank->articulations.size(); ++a) {
    const auto& art = bank->articulations[a];
    // spuStart is an ABSOLUTE SPU address; the sample vector starts at `spuDest` (index = spuStart - spuDest).
    const std::uint32_t at = art.spuStart - bank->spuDest;
    const std::uint32_t end = (a + 1 < bank->articulations.size()
                                   ? bank->articulations[a + 1].spuStart - bank->spuDest
                                   : static_cast<std::uint32_t>(bank->samples.size()));
    std::vector<std::int16_t> pcm;
    if (at < bank->samples.size() && end > at && end <= bank->samples.size()) {
      pcm = akseq::play::decodeSpuAdpcm(
          std::span<const std::uint8_t>(bank->samples.data() + at, end - at));
    }
    int peak = 0;
    for (const auto s : pcm) peak = std::max(peak, std::abs(static_cast<int>(s)));
    std::printf(
        "  art %2zu: spu %6u..%6u (%5u B) loop %6u unity %3d fine %+4d rate %5u pcm %5zu peak %5d\n", a, at,
        end, end - at, art.spuLoop, art.unityKey, art.fineTuneCents, art.storedRateHz, pcm.size(), peak);
    if (a == 4) {
      std::printf("    art2 pcm:");
      for (const auto v : pcm) std::printf(" %d", v);
      std::printf("\n");
      // THE SAME ROW DECODED TWICE IN A ROW: the second pass starts with the first pass's tail as
      // predictor history, which is what the voice carries after a loop wrap.
      std::vector<std::uint8_t> twice(bank->samples.begin() + static_cast<std::ptrdiff_t>(at),
                                      bank->samples.begin() + static_cast<std::ptrdiff_t>(end));
      twice.insert(twice.end(), bank->samples.begin() + static_cast<std::ptrdiff_t>(at),
                   bank->samples.begin() + static_cast<std::ptrdiff_t>(end));
      const auto both = akseq::play::decodeSpuAdpcm(twice);
      std::printf("    art2 pass2:");
      for (std::size_t i = pcm.size(); i < both.size(); ++i) std::printf(" %d", both[i]);
      std::printf("\n    art2 headers:");
      for (std::uint32_t b = at; b < end; b += 16)
        std::printf(" %02X/%02X", bank->samples[b], bank->samples[b + 1]);
      std::printf("\n");
    }
  }
  {
    std::size_t trackIndex = 0;
    for (const auto& tr : converted.value.tracks) {
      std::map<int,int> progs;
      for (const auto& e : tr.events) if (e.opcode == 0xA1) ++progs[e.raw[0]];
      std::printf("  PROGRAMS track %zu:", trackIndex++);
      for (const auto& kv : progs) std::printf(" %d x%d", kv.first, kv.second);
      std::printf("\n");
    }
  }
  {
    std::size_t ti = 0;
    for (const auto& tr : converted.value.tracks) {
      int shown = 0;
      for (const auto& e : tr.events) {
        if (ti == 3 && shown++ < 14)
          std::printf("  NOTE t3 tick %d op %02X key %d\n", e.tick, e.opcode, e.key);
      }
      ++ti;
    }
  }
  std::map<int, int> programUses;
  int trackWithResident = -1;
  for (std::size_t t = 0; t < converted.value.tracks.size(); ++t) {
    for (const auto& e : converted.value.tracks[t].events) {
      if (e.opcode == 0xA1) {
        ++programUses[e.raw[0]];
        if (e.raw[0] < 8 && trackWithResident < 0) trackWithResident = static_cast<int>(t);
      }
    }
  }
  std::printf("sequence program changes:");
  for (const auto& [p, n] : programUses) {
    std::printf(" prog %d x%d -> art %zu", p, n, bank->articulationForProgram(p));
  }
  std::printf("; first track naming a resident slot: %d\n", trackWithResident);
  // THE PLAYER'S SONG LOOP, derived exactly as playback derives it (Playback reads these two getters).
  {
    akseq::play::PlayerOptions po;
    po.sampleRate = 44100;
    po.loop = true;
    po.bank = bank;
    akseq::play::Player player(converted.value, po);
    std::printf("player song loop: %d..%d ticks\n", player.loopStartTick(), player.loopEndTick());
  }
  // NOTE DENSITY IN THE LAST 768 TICKS (the wrong-loop region the app played for ever): if the arpeggio
  // channels carry none, the app's [3552..4320] loop is where "channels 3/4 went silent" comes from.
  for (std::size_t t = 0; t < converted.value.tracks.size(); ++t) {
    int late = 0, early = 0;
    for (const auto& e : converted.value.tracks[t].events) {
      if (e.key >= 0 && e.category == akseq::codec::akao::Category::Note) {
        if (e.tick >= 3552) ++late;
        else ++early;
      }
    }
    std::printf("  trk %zu notes: %d before 3552, %d in [3552..4320]\n", t, early, late);
  }
  // WHERE THE RESIDENT-SLOT NOTES SIT IN TIME, and the loop region, so a silence near the loop can be told
  // apart from a silence anywhere (the 2026-11-08 report: the short SFX tones were inaudible AND the loop
  // point sounded wrong).
  for (std::size_t t = 0; t < converted.value.tracks.size(); ++t) {
    const auto& tr = converted.value.tracks[t];
    if (t == 0 || tr.loops) {
      std::printf("loop track %zu: loops %d loopPoint tick %u loopEnd tick %u end %d\n", t, tr.loops ? 1 : 0,
                  tr.loopPoint, tr.loopEnd, tr.endTick);
    }
    for (const auto& e : tr.events) {
      if (e.opcode == 0xA1 && e.raw[0] < 8) {
        std::printf("  resident-slot program %d on track %zu at tick %d\n", e.raw[0], t, e.tick);
      }
    }
  }
  // THE RAW FF5 TRACK LOOP FACTS: loopAddress/loopTick ($F0), endTick, loopsForever; and every $F0/$F1
  // event with its tick, so the infinite loop's bracket can be told apart from the counted sub-loops.
  int notesShown[8] = {0,0,0,0,0,0,0,0};
  for (const auto& tr : decoded.value.tracks) {
    for (const auto& e : tr.events) {
      if (e.opcode == 0xF5) std::printf("  $F5 EchoVolume track %d tick %d operand %u\n", tr.index, e.tick, e.raw[0]);
    }
  }
  for (const auto& tr : decoded.value.tracks) {
    std::printf("  ff5 track %d: endTick %d loopTick %d loopAddress %04X loopsForever %d\n", tr.index,
                tr.endTick, tr.loopTick, tr.loopAddress, tr.loopsForever ? 1 : 0);
    for (const auto& e : tr.events) {
      if (e.opcode == 0xEA)
        std::printf("  EA program track %d tick %d operand %u\n", tr.index, e.tick, e.raw[0]);
      if (e.opcode == 0xD4)
        std::printf("  $D4 Pan track %d tick %d value %u\n", tr.index, e.tick, e.raw[0]);
      if (e.opcode == 0xDE)
        std::printf("  $DE NoiseOn track %d tick %d operand %u\n", tr.index, e.tick, e.raw[0]);
      if (e.opcode == 0xD6)
        std::printf("  D6 slide track %d tick %d op %u %u\n", tr.index, e.tick, e.raw[0], e.raw[1]);
      if (e.opcode == 0xD5 || e.opcode == 0xD6)
        std::printf("  $%02X pitch track %d tick %d op %u %u\n", e.opcode, tr.index, e.tick, e.raw[0], e.raw[1]);
      if (e.opcode == 0xD7)
        std::printf("  $D7 VibratoOn track %d tick %d delay %u rate %u depth %u\n", tr.index, e.tick,
                    e.raw[0], e.raw[1], e.raw[2]);
    }
    for (const auto& e : tr.events) {
      if (e.opcode == 0xF0 || e.opcode == 0xF1) {
        std::printf("    %s @%04X tick %d operand %02X\n", e.opcode == 0xF0 ? "$F0" : "$F1", e.address,
                    e.tick, e.raw[0]);
      }
    }
  }
  // And what the CONVERTED track carries: every 0xC8/0xC9/0xCA with tick and offset.
  for (std::size_t t = 0; t < converted.value.tracks.size(); ++t) {
    const auto& tr = converted.value.tracks[t];
    for (const auto& e : tr.events) {
      if (e.opcode == 0xC8 || e.opcode == 0xC9 || e.opcode == 0xCA) {
        std::printf("    conv trk %zu %s tick %d offset %u\n", t,
                    e.opcode == 0xC8 ? "0xC8 LoopStart" : e.opcode == 0xC9 ? "0xC9 LoopUntil" : "0xCA LoopAgain",
                    e.tick, e.offset);
      }
    }
  }
  return 0;
}

}  // namespace

// `sfx3 <spc> <outdir>`: one sustained note on program 2 through the real Player, so the voice's loop
// behaviour is visible sample by sample.
int sfx3Mode(const fs::path& spcPath, const fs::path& outDir) {
  const auto bytes = readAll(spcPath);
  auto bank = akseq::play::buildSnesSpcSlotBankForImport(bytes, nullptr);
  if (bank == nullptr || bank->empty()) return 20;
  Sequence seq;
  seq.trackBits = 1;
  seq.tracks.resize(1);
  auto add = [&](std::uint8_t op, const char* mn, int tick, std::int32_t key = -1,
                 std::int32_t dur = 0, std::uint8_t a = 0) {
    akseq::codec::akao::Event e;
    e.opcode = op;
    e.mnemonic = mn;
    e.tick = tick;
    e.key = key;
    e.duration = dur;
    e.raw = {a, 0, 0};
    seq.tracks[0].events.push_back(e);
  };
  add(0xA1, "ProgramChange", 0, -1, 0, 2);
  seq.tracks[0].events.back().category = akseq::codec::akao::Category::Control;
  add(0x98, "Note", 0, 41, 600);
  seq.tracks[0].events.back().category = akseq::codec::akao::Category::Note;
  seq.tracks[0].events.back().deltaTime = 600;
  add(0xA0, "End", 600);
  seq.tracks[0].events.back().category = akseq::codec::akao::Category::End;
  seq.tracks[0].endTick = 600;
  seq.tracks[0].reachedEnd = true;
  akseq::play::PlayerOptions options;
  options.sampleRate = 44100;
  options.loop = false;
  options.bank = bank;
  options.snesAdditivePitchSlide = true;
  options.snesPitchModulation = true;
  akseq::play::Player player(seq, options);
  std::vector<std::int16_t> pcm(44100 / 2);
  player.render(pcm.data(), pcm.size() / 2);
  writeWav(outDir / "sfx3_one_note.wav", pcm, 44100);
  for (std::size_t i = 0; i < pcm.size() / 2 && i < 44100 / 20; i += 49) {
    std::printf("sfx3 %4.1f ms %6d\n", static_cast<double>(i) / 44.1, pcm[i]);
  }
  return 0;
}

// `dump ff5 <spc> <track>`: EVERY decoded V3 event and EVERY converted event on one track, the slot bank's
// row geometry and its streamed-sample attaches. `inspect` prints aggregates; the question "what pitch does
// this track actually ask for, and which row does it reach" needs the event list itself.
int dumpMode(const fs::path& spcPath, int track) {
  const auto bytes = readAll(spcPath);
  auto bank = akseq::play::buildSnesSpcSlotBankForImport(bytes, nullptr);
  auto decoded = snes::decodeFf5SpcSong(bytes);
  if (bank == nullptr || !decoded.ok()) return 40;
  snes::Ff5ConvertOptions opts{};
  opts.songSampleIds = decoded.value.sampleIds;
  opts.useSampleIdsAsPrograms = true;
  auto converted = snes::convertFf5SongToFf7(decoded.value, opts);
  if (!converted.ok()) return 41;
  std::printf("bank: %zu rows, %zu streamed sample(s), %zu sample bytes\n", bank->articulations.size(),
              bank->streamedSamples.size(), bank->samples.size());
  for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
    const auto& a = bank->articulations[i];
    std::printf("  row %2zu slot %d srcBytes %u srcOffset %u srcLoop %u spu %u/%u rate %u unity %d fine "
                "%+d\n",
                i, static_cast<int>(a.sourceDirSlot), a.sourceBrrBytes, a.sourceBrrOffset,
                a.sourceBrrLoop, a.spuStart, a.spuLoop, a.storedRateHz, a.unityKey, a.fineTuneCents);
  }
  for (const auto& stream : bank->streamedSamples) {
    std::printf("  streamed: start %u loop %u attack %u updateHz %.4f frames %zu\n", stream.startAddress,
                stream.loopAddress, stream.attackBytes, stream.updateHz, stream.frames.size());
  }
  if (track < 0 || static_cast<std::size_t>(track) >= decoded.value.tracks.size()) return 42;
  const snes::Ff5Track& raw = decoded.value.tracks[static_cast<std::size_t>(track)];
  std::printf("decoded track %d: %zu events, %zu notes, %zu pitch slides\n", track, raw.events.size(),
              raw.notes.size(), raw.pitchSlides.size());
  for (const auto& e : raw.events) {
    std::printf("  V3 addr %04X tick %6d op %02X raw %02X %02X %02X %s\n", e.address, e.tick, e.opcode,
                static_cast<unsigned>(e.raw[0]), static_cast<unsigned>(e.raw[1]),
                static_cast<unsigned>(e.raw[2]), e.mnemonic != nullptr ? e.mnemonic : "?");
  }
  for (const auto& n : raw.notes) {
    std::printf("  V3 note addr %04X tick %6d key %3d dur %4d sounding %4d op %02X cls %d program %d\n",
                n.address, n.tick, n.key, n.duration, n.sounding, n.opcode, static_cast<int>(n.cls),
                n.program);
  }
  for (const auto& s : raw.pitchSlides) {
    std::printf("  V3 slide addr %04X tick %6d lengthOp %u semitoneOp %d\n", s.address, s.tick,
                static_cast<unsigned>(s.lengthOperand), static_cast<int>(s.semitoneOperand));
  }
  if (static_cast<std::size_t>(track) >= converted.value.tracks.size()) return 43;
  std::printf("converted track %d events:\n", track);
  for (const auto& e : converted.value.tracks[static_cast<std::size_t>(track)].events) {
    std::printf("  CV tick %6d op %02X key %3d dur %5d raw %02X %02X %02X\n", e.tick, e.opcode, e.key,
                e.duration, static_cast<unsigned>(e.raw[0]), static_cast<unsigned>(e.raw[1]),
                static_cast<unsigned>(e.raw[2]));
  }
  return 0;
}

// Pearson correlation of two int16 buffers over their common length.
double pcmCorrelation(const std::vector<std::int16_t>& a, const std::vector<std::int16_t>& b) {
  const std::size_t n = std::min(a.size(), b.size());
  if (n == 0) return 0.0;
  double ma = 0.0;
  double mb = 0.0;
  for (std::size_t i = 0; i < n; ++i) {
    ma += a[i];
    mb += b[i];
  }
  ma /= static_cast<double>(n);
  mb /= static_cast<double>(n);
  double num = 0.0;
  double da = 0.0;
  double db = 0.0;
  for (std::size_t i = 0; i < n; ++i) {
    const double x = static_cast<double>(a[i]) - ma;
    const double y = static_cast<double>(b[i]) - mb;
    num += x * y;
    da += x * x;
    db += y * y;
  }
  return (da > 0.0 && db > 0.0) ? num / std::sqrt(da * db) : 0.0;
}

// `geom ff5 <spc> <slot> [outdir]`: the cartridge's own decode of one DIR slot beside what each candidate
// STORAGE GEOMETRY costs it. For each rate band and each loop-start rule the solver is asked for a plan, the
// source is extended/resampled exactly as `transcodeSnesBrrSample` does, encoded with the production
// `encodeSpuAdpcm`, decoded again, and the round trip is correlated with the resampled source (the ideal).
// This is the measurement the user's "test alternative storage geometries and pick by correlation" asks for;
// it changes nothing in the bank.
int geomMode(const fs::path& spcPath, int slot, const fs::path& outDir) {
  const auto bytes = readAll(spcPath);
  auto parsed = snes::SpcSnapshot::fromBytes(bytes);
  if (!parsed.ok()) return 60;
  const auto aram = parsed.value.aram();
  const auto dsp = parsed.value.dsp();
  const std::uint32_t dirBase = static_cast<std::uint32_t>(dsp[0x5D]) << 8;
  const std::uint32_t entry = dirBase + 4u * static_cast<std::uint32_t>(slot);
  if (entry + 4u > aram.size()) return 61;
  const std::uint32_t start = static_cast<std::uint32_t>(aram[entry] | (aram[entry + 1u] << 8));
  const std::uint32_t loop = static_cast<std::uint32_t>(aram[entry + 2u] | (aram[entry + 3u] << 8));
  std::size_t payloadEnd = start;
  for (int block = 0; block < 0x400 && payloadEnd + 9u <= aram.size(); ++block) {
    const bool end = (aram[payloadEnd] & 1u) != 0;
    payloadEnd += 9u;
    if (end) break;
  }
  const std::size_t payloadBytes = payloadEnd - start;
  const auto body = akseq::play::decodeBrr(aram.subspan(start, payloadBytes));
  const auto& pcm = body.pcm;
  const std::size_t total = pcm.size();
  std::size_t sourceLoop = total;
  if (loop > start && (loop - start) % 9u == 0 && (loop - start) / 9u * 16u < total) {
    sourceLoop = (loop - start) / 9u * 16u;
  }
  const std::size_t period =
      sourceLoop < total
          ? akseq::play::measureLoopPeriodSource(
                std::span<const std::int16_t>(pcm.data() + sourceLoop, total - sourceLoop))
          : 0;
  std::int16_t peak = 0;
  for (const auto s : pcm) peak = std::max<std::int16_t>(peak, static_cast<std::int16_t>(s < 0 ? -s : s));
  std::printf("slot %d: DIR %04X/%04X payload %zu bytes (%zu blocks, %zu samples) loop sample %zu peak %d "
              "period %zu\n",
              slot, start, loop, payloadBytes, payloadBytes / 9, total, sourceLoop,
              static_cast<int>(peak), period);
  const std::size_t bodyLen = total - sourceLoop;
  (void)bodyLen;
  std::vector<std::int16_t> bodyPcm(pcm.begin() + static_cast<std::ptrdiff_t>(sourceLoop), pcm.end());
  std::printf("  source body peak %d\n", [&] {
    std::int16_t p = 0;
    for (const auto s : bodyPcm) p = std::max<std::int16_t>(p, static_cast<std::int16_t>(s < 0 ? -s : s));
    return static_cast<int>(p);
  }());
  for (const bool keepStart : {true, false}) {
    for (const double maxRate : {60000.0, 120000.0, 240000.0}) {
      const auto plan = akseq::play::planExactLoop(total, sourceLoop, static_cast<double>(period), 32000.0,
                                                   24000.0, maxRate, 40, keepStart);
      if (!plan.solved) {
        std::printf("  keepStart %d band %6.0f: UNSOLVED\n", keepStart ? 1 : 0, maxRate);
        continue;
      }
      std::vector<std::int16_t> extended(pcm.begin(), pcm.end());
      for (std::size_t copy = 0; copy < plan.copies; ++copy) {
        extended.insert(extended.end(), pcm.begin() + static_cast<std::ptrdiff_t>(sourceLoop), pcm.end());
      }
      auto resampled = akseq::play::resamplePcm(extended, 32000.0, plan.rate, plan.startSource, true);
      if (resampled.size() < plan.outputSamples ||
          resampled.size() - plan.outputSamples > akseq::play::kPsxSamplesPerBlock) {
        std::printf("  keepStart %d band %6.0f: rate %6.0f LENGTH MISMATCH %zu vs %zu\n", keepStart ? 1 : 0,
                    maxRate, plan.rate, resampled.size(), plan.outputSamples);
        continue;
      }
      resampled.resize(plan.outputSamples);
      const auto encoded = akseq::play::encodeSpuAdpcm(resampled, static_cast<std::int64_t>(plan.startOutput));
      const auto roundTrip = akseq::play::decodeSpuAdpcm(encoded.blocks);
      const double corrAll = pcmCorrelation(resampled, roundTrip);
      // The loop is what keeps sounding, so measure it on its own too.
      std::vector<std::int16_t> idealLoop(resampled.begin() + static_cast<std::ptrdiff_t>(plan.startOutput),
                                          resampled.end());
      std::vector<std::int16_t> encLoop(roundTrip.begin() + static_cast<std::ptrdiff_t>(plan.startOutput),
                                        roundTrip.begin() + static_cast<std::ptrdiff_t>(
                                            std::min(roundTrip.size(), resampled.size())));
      const double corrLoop = pcmCorrelation(idealLoop, encLoop);
      // The stored row's amplitude quantisation, as the median absolute step (a 4096-step grid shows as a
      // multiple of 2048 here; the cartridge's own decode steps are ~1,000-7,000 at 32 kHz).
      std::vector<double> steps;
      for (std::size_t i = 1; i < roundTrip.size(); ++i) {
        steps.push_back(std::fabs(static_cast<double>(roundTrip[i]) - static_cast<double>(roundTrip[i - 1])));
      }
      std::sort(steps.begin(), steps.end());
      const double medianStep = steps.empty() ? 0.0 : steps[steps.size() / 2];
      std::int16_t outPeak = 0;
      for (const auto s : roundTrip) outPeak = std::max<std::int16_t>(outPeak, static_cast<std::int16_t>(s < 0 ? -s : s));
      std::printf("  keepStart %d band %6.0f: rate %7.0f copies %2zu startSrc %3zu startOut %3zu out %4zu "
                  "blocks %2zu peak %5d medStep %6.0f corrAll %.4f corrLoop %.4f\n",
                  keepStart ? 1 : 0, maxRate, plan.rate, plan.copies, plan.startSource, plan.startOutput,
                  plan.outputSamples, encoded.blocks.size() / 16u, static_cast<int>(outPeak), medianStep,
                  corrAll, corrLoop);
      if (!outDir.empty()) {
        char name[128];
        std::snprintf(name, sizeof name, "slot%d_%s_%0.0f", slot, keepStart ? "keep" : "move", plan.rate);
        const fs::path idealPath = outDir / (std::string(name) + "_ideal.raw");
        const fs::path encPath = outDir / (std::string(name) + "_enc.raw");
        std::ofstream idealOut(idealPath, std::ios::binary);
        idealOut.write(reinterpret_cast<const char*>(resampled.data()),
                       static_cast<std::streamsize>(resampled.size() * 2));
        std::ofstream encOut(encPath, std::ios::binary);
        encOut.write(reinterpret_cast<const char*>(roundTrip.data()),
                     static_cast<std::streamsize>(roundTrip.size() * 2));
        std::printf("    wrote %s / %s\n", idealPath.string().c_str(), encPath.string().c_str());
      }
    }
  }
  return 0;
}

// `brr <file> <offset> <length>`: decodeBrr over raw bytes, every sample printed (cross-check aid).
int brrMode(const fs::path& file, std::size_t offset, std::size_t length) {
  const auto bytes = readAll(file);
  if (offset + length > bytes.size()) return 30;
  const auto decoded = akseq::play::decodeBrr(std::span<const std::uint8_t>(bytes.data() + offset, length));
  for (const auto v : decoded.pcm) std::printf("%d\n", v);
  return 0;
}

// `echo <spc>`: the snapshot's live EVOL beside the EVOL each converted 0xEA ReverbDepth cue implies (the
// echo-calibration audit: a converter that maps a driver's echo-volume operand 1:1 where the driver
// halves it shows here as cue EVOL = 2 x snapshot EVOL).
int echoMode(const fs::path& spcPath) {
  const auto bytes = readAll(spcPath);
  if (bytes.size() < 0x10180) return 40;
  const int evol = std::max<int>(static_cast<std::int8_t>(bytes[0x10100 + 0x2C]),
                                 static_cast<std::int8_t>(bytes[0x10100 + 0x3C]));
  const std::string route = routeFor(bytes);
  Sequence converted;
  if (route == "ff4") {
    auto r = snes::decodeSpcToFf7(bytes);
    if (!r.ok()) return 44;
    converted = std::move(r.value);
  } else if (route == "v4") {
    const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
    if (!snapshot.ok()) return 41;
    auto r = snes::decodeFf6SpcToFf7(snapshot.value);
    if (!r.ok()) return 44;
    converted = std::move(r.value);
  } else if (route == "ff5") {
    auto decoded = snes::decodeFf5SpcSong(bytes);
    if (!decoded.ok()) return 42;
    auto r = snes::convertFf5SongToFf7(decoded.value, {});
    if (!r.ok()) return 44;
    converted = std::move(r.value);
  } else {
    return 43;
  }
  std::map<int, int> cueEvols;
  for (const auto& tr : converted.tracks) {
    for (const auto& e : tr.events) {
      if (e.opcode == 0xEA) {
        const int depth = e.raw[0] | (e.raw[1] << 8);
        ++cueEvols[(depth * 127 + 5120) / 10240];
      }
    }
  }
  std::printf("%-6s snapshot EVOL %3d | cue EVOL:", route.c_str(), evol);
  for (const auto& [v, n] : cueEvols) std::printf(" %d(x%d)", v, n);
  std::printf("\n");
  return 0;
}

// `bank5 <spc>`: what the FF5 slot bank built for this snapshot -- rows, streamed samples, the detail line.
int bank5Mode(const fs::path& spcPath) {
  const auto bytes = readAll(spcPath);
  std::string detail;
  auto bank = akseq::play::buildSnesSpcSlotBankForImport(bytes, &detail);
  if (bank == nullptr) {
    std::printf("slot bank refused: %s\n", detail.c_str());
    return 21;
  }
  std::printf("rows %zu, streamed samples %zu, sampleSize %u, spuDest %u\n",
              bank->articulations.size(), bank->streamedSamples.size(), bank->sampleSize, bank->spuDest);
  {
    const std::size_t art = bank->articulationForProgram(4);
    std::uint32_t hi = 0;
    for (const auto& a : bank->articulations) hi = std::max(hi, a.spuStart);
    std::printf("slot4 -> art %zu: start %u loop %u (highest row start %u)\n", art,
                bank->articulations[art].spuStart, bank->articulations[art].spuLoop, hi);
  }
  for (const auto& s : bank->streamedSamples) {
    std::printf("  streamed: frames %zu updateHz %.3f start %u\n", s.frames.size(), s.updateHz,
                s.startAddress);
  }
  std::printf("detail tail: %s\n",
              detail.size() > 500 ? detail.substr(detail.size() - 500).c_str() : detail.c_str());
  return 0;
}

// `sustain <spc> <program> <key> <seconds> <out.wav>`: ONE note on one program, held with a flat
// envelope -- the user's experiment for the FF5 resident noise sample: play SC 04 alone, no ADSR shaping,
// and let it sustain, so what is heard is the SAMPLE itself (looped) and nothing else.
int sustainMode(const fs::path& spcPath, int program, int key, int seconds, const fs::path& out) {
  const auto bytes = readAll(spcPath);
  auto bank = akseq::play::buildSnesSpcSlotBankForImport(bytes, nullptr);
  if (bank == nullptr || bank->empty()) return 50;
  Sequence seq;
  const bool ff6Class = spcPath.string().find("FF6SNES") != std::string::npos ||
                        spcPath.string().find("CTSNES") != std::string::npos;
  if (ff6Class) {
    // THE FF6/CT SUSTAIN PROBE (docs/175 WP-A): ONE note on ONE program through the snapshot's own
    // slot bank, the same construction the ff5 path uses.
    const auto parsed = snes::SpcSnapshot::fromBytes(bytes);
    if (!parsed.ok()) return 51;
    auto converted = snes::decodeFf6SpcToFf7(parsed.value);
    if (!converted.ok()) return 52;
    seq = std::move(converted.value);
    seq.tracks.clear();
    akseq::codec::akao::Track one;
    one.offset = 0;
    one.endTick = seconds * 48;
    one.reachedEnd = true;
    akseq::codec::akao::Event e;
    e.opcode = 0xA1; e.mnemonic = "ProgramChange"; e.tick = 0;
    e.category = akseq::codec::akao::Category::Control;
    e.raw = {static_cast<std::uint8_t>(program), 0, 0};
    e.operand = program;
    e.operandBytes = 1;
    one.events.push_back(e);
    akseq::codec::akao::Event n;
    n.opcode = 0x98; n.mnemonic = "Note"; n.tick = 4; n.key = key; n.duration = seconds * 48;
    n.deltaTime = seconds * 48; n.category = akseq::codec::akao::Category::Note;
    one.events.push_back(n);
    akseq::codec::akao::Event end;
    end.opcode = 0xA0; end.mnemonic = "End"; end.tick = seconds * 48 + 4;
    end.category = akseq::codec::akao::Category::End;
    one.events.push_back(end);
    seq.trackBits = 1;
    seq.tracks.push_back(std::move(one));
    akseq::play::PlayerOptions options;
    options.sampleRate = 44100; options.loop = false; options.bank = bank;
    options.directArticulation = bank->articulationForProgram(program);
    akseq::play::Player player(seq, options);
    std::vector<std::int16_t> pcm(44100u * 2u * static_cast<std::uint32_t>(seconds));
    player.render(pcm.data(), pcm.size() / 2);
    writeWav(out, pcm, 44100);
    std::printf("wrote %s (ff6/ct program %d key %d, %d s)\n", out.string().c_str(), program, key,
                seconds);
    return 0;
  }
  seq.trackBits = 1;
  seq.tracks.resize(1);
  akseq::codec::akao::Event e;
  e.opcode = 0xA1; e.mnemonic = "ProgramChange"; e.tick = 0; e.category = akseq::codec::akao::Category::Control;
  e.raw = {static_cast<std::uint8_t>(program), 0, 0};
  seq.tracks[0].events.push_back(e);
  akseq::codec::akao::Event n;
  n.opcode = 0x98; n.mnemonic = "Note"; n.tick = 4; n.key = key; n.duration = seconds * 48;
  n.deltaTime = seconds * 48; n.category = akseq::codec::akao::Category::Note;
  seq.tracks[0].events.push_back(n);
  akseq::codec::akao::Event end;
  end.opcode = 0xA0; end.mnemonic = "End"; end.tick = seconds * 48 + 4; end.category = akseq::codec::akao::Category::End;
  seq.tracks[0].events.push_back(end);
  seq.tracks[0].endTick = seconds * 48;
  akseq::play::PlayerOptions options;
  options.sampleRate = 44100; options.loop = false; options.bank = bank;
  options.snesAdditivePitchSlide = true; options.snesPitchModulation = true;
  // THE ROW IS SELECTED DIRECTLY: the slot bank keys rows by SRCN slot, and `articulationForProgram` maps
  // program -> slot for it, so the row for `program` IS the slot. Setting it directly removes any doubt
  // about a ProgramChange cue being applied before the note.
  options.directArticulation = bank->articulationForProgram(program);
  akseq::play::Player player(seq, options);
  std::vector<std::int16_t> pcm(44100u * 2u * static_cast<std::uint32_t>(seconds));
  player.render(pcm.data(), pcm.size() / 2);
  writeWav(out, pcm, 44100);
  std::printf("wrote %s (program %d key %d, %d s, %zu frames of the row's loop)\n", out.string().c_str(),
              program, key, seconds, bank->articulations[bank->articulationForProgram(program)].spuStart);
  return 0;
}

// `onenote <in.spc> <out.spc> [noteTicks]`: RE-AUTHOR the snapshot as ONE sustained note on channel 3.
//
// The user's request (2026-11-10): "connect to the MCP server ... and WIPE all commands / effects / etc except
// the ONE NOTE that is on channel 3 at the beginning ... one noise sample that plays sustained with no
// envelope at full volume, no LFOs anywhere". The in-app MCP is a read/playback seam with no document edit
// tool, and 8Cetra's edit model is surgical byte editing (same-octave pitch, eleven durations) rather than
// structural authoring -- so the achievable route is a purged DOCUMENT loaded through the one mutating path
// the seam does have (`akseq_load_song`). This mode builds that document with the app's own FF5 writer:
//   * keep the noise track's programme change (0xA1) and its first Note event, extended to `noteTicks`;
//   * keep one Tempo event (the song needs one) at tick 0;
//   * drop EVERY other event on that track (volume/pan/expression/LFO/pitch slide/loop) and empty the other
//     seven tracks down to a single End at tick 0;
//   * re-export a full-size .spc through `exportFf5Spc` on the SAME snapshot, so the driver, bank and sample
//     bytes are the ones the user's file already carries.
// The result loaded into 8Cetra is one sustained note with the row's own neutral envelope and no effects.
int oneNoteMode(const fs::path& in, const fs::path& out, int noteTicks) {
  namespace snes = akseq::codec::snes;
  namespace akao = akseq::codec::akao;
  const auto bytes = readAll(in);
  auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
  if (!snapshot.ok()) {
    std::printf("onenote: not a .spc snapshot (%s)\n", snapshot.error.detail.c_str());
    return 70;
  }
  auto decoded = snes::decodeFf5SpcToFf7(bytes);
  if (!decoded.ok()) {
    std::printf("onenote: decode failed (%s)\n", decoded.error.detail.c_str());
    return 71;
  }
  Sequence seq = decoded.value;
  const std::size_t kKeepTrack = 2;  // channel 3, 0-based
  if (seq.tracks.size() <= kKeepTrack) {
    std::printf("onenote: the snapshot has %zu track(s), no channel 3\n", seq.tracks.size());
    return 72;
  }
  // Templates cloned from the decoded document, so the exported encodings are the ones the document uses.
  akao::Event endTemplate;
  akao::Event tempoTemplate;
  akao::Event programTemplate;
  akao::Event noteTemplate;
  akao::Event volumeTemplate;
  akao::Event panTemplate;
  akao::Event attackTemplate;
  akao::Event decaySustainTemplate;
  akao::Event sustainModeTemplate;
  akao::Event sustainRateTemplate;
  bool haveEnd = false;
  bool haveTempo = false;
  bool haveProgram = false;
  bool haveNote = false;
  bool haveVolume = false;
  bool havePan = false;
  bool haveAttack = false;
  bool haveDecaySustain = false;
  bool haveSustainMode = false;
  bool haveSustainRate = false;
  for (const auto& tr : decoded.value.tracks) {
    for (const auto& e : tr.events) {
      if (!haveEnd && e.category == akao::Category::End) {
        endTemplate = e;
        haveEnd = true;
      }
      if (!haveTempo && e.category == akao::Category::Tempo) {
        tempoTemplate = e;
        haveTempo = true;
      }
      if (!haveVolume && e.opcode == 0xA3) {
        volumeTemplate = e;
        haveVolume = true;
      }
      if (!havePan && e.opcode == 0xAA) {
        panTemplate = e;
        havePan = true;
      }
      if (!haveAttack && e.opcode == 0xAD) {
        attackTemplate = e;
        haveAttack = true;
      }
      if (!haveDecaySustain && e.opcode == 0xB0) {
        decaySustainTemplate = e;
        haveDecaySustain = true;
      }
      if (!haveSustainMode && e.opcode == 0xBB) {
        sustainModeTemplate = e;
        haveSustainMode = true;
      }
      if (!haveSustainRate && e.opcode == 0xB1) {
        sustainRateTemplate = e;
        haveSustainRate = true;
      }
    }
  }
  for (const auto& e : decoded.value.tracks[kKeepTrack].events) {
    if (!haveProgram && e.opcode == 0xA1) {
      programTemplate = e;
      haveProgram = true;
    }
    if (!haveNote && e.category == akao::Category::Note) {
      noteTemplate = e;
      haveNote = true;
    }
  }
  if (!haveEnd || !haveTempo || !haveProgram || !haveNote) {
    std::printf("onenote: templates missing (end %d tempo %d program %d note %d)\n", haveEnd, haveTempo,
                haveProgram, haveNote);
    return 73;
  }
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    akao::Track& tr = seq.tracks[t];
    tr.events.clear();
    tr.loops = false;
    tr.loopPoint = 0;
    tr.loopEnd = 0;
    tr.reachedEnd = true;
    if (t != kKeepTrack) {
      akao::Event end = endTemplate;
      end.tick = 0;
      end.offset = 0;
      tr.events.push_back(end);
      tr.endTick = 0;
      continue;
    }
    akao::Event tempo = tempoTemplate;
    tempo.tick = 0;
    tempo.offset = 0;
    tr.events.push_back(tempo);
    akao::Event program = programTemplate;
    program.tick = 0;
    program.offset = 0;
    tr.events.push_back(program);
    // FULL VOLUME AND CENTRE PAN FROM THE FIRST TICK. The user, after loading the purged document:
    // "there is an attack on the note happening, it doesn't start at full volume for both left and right,
    // it starts at the channel volume being 0 and then slowly fading in on the right speaker." The exported
    // .spc without these kept the BASE snapshot's driver shadow state (volume 0 / hard right) and the driver's
    // own start fade; explicit 0xA3 Volume 127 and 0xAA Pan 64 at tick 0 make both channels full from the
    // first tick. The writer maps them back to the driver's $D2/$D4.
    if (haveVolume) {
      akao::Event volume = volumeTemplate;
      volume.tick = 0;
      volume.offset = 0;
      volume.raw = {127, 0, 0};
      volume.operandBytes = 1;
      tr.events.push_back(volume);
    }
    if (havePan) {
      akao::Event pan = panTemplate;
      pan.tick = 0;
      pan.offset = 0;
      pan.raw = {64, 0, 0};  // centre
      pan.operandBytes = 1;
      tr.events.push_back(pan);
    }
    // THE FLAT ENVELOPE, WRITTEN EXPLICITLY. The purged model carries no ADSR events, so the FF5 writer
    // emitted no $EB-$EE commands and the driver used the BASE snapshot's instrument table -- which is where
    // the slow attack the user hears in an exported .spc comes from. These are the converter's own flat
    // default values (S-DSP AR 15, DR 7, SL 7, SR 0 = "instant attack, full sustain, no decay", i.e. the
    // FF7 model fields attack 0, decay 8, sustain 15, sustain mode hold, sustain rate 127).
    if (haveAttack) {
      akao::Event attack = attackTemplate;
      attack.tick = 0;
      attack.offset = 0;
      attack.raw = {0, 0, 0};
      attack.operandBytes = 1;
      tr.events.push_back(attack);
    }
    if (haveDecaySustain) {
      akao::Event decaySustain = decaySustainTemplate;
      decaySustain.tick = 0;
      decaySustain.offset = 0;
      decaySustain.raw = {8, 15, 0};
      decaySustain.operandBytes = 2;
      tr.events.push_back(decaySustain);
    }
    if (haveSustainMode) {
      akao::Event sustainMode = sustainModeTemplate;
      sustainMode.tick = 0;
      sustainMode.offset = 0;
      sustainMode.raw = {1, 0, 0};  // hold
      sustainMode.operandBytes = 1;
      tr.events.push_back(sustainMode);
    }
    if (haveSustainRate) {
      akao::Event sustainRate = sustainRateTemplate;
      sustainRate.tick = 0;
      sustainRate.offset = 0;
      sustainRate.raw = {127, 0, 0};
      sustainRate.operandBytes = 1;
      tr.events.push_back(sustainRate);
    }
    akao::Event note = noteTemplate;
    note.tick = 0;
    note.offset = 0;
    note.duration = noteTicks;
    note.deltaTime = noteTicks;
    tr.events.push_back(note);
    // RE-STATE THE CENTRE PAN AFTER KEY-ON: the driver's instrument selection can apply the sample's own pan
    // at key-on, which is what makes an exported .spc hard-right even though a $D4 was written earlier.
    if (havePan) {
      akao::Event panAfter = panTemplate;
      panAfter.tick = 1;
      panAfter.offset = 0;
      panAfter.raw = {64, 0, 0};
      panAfter.operandBytes = 1;
      tr.events.push_back(panAfter);
    }
    akao::Event end = endTemplate;
    end.tick = noteTicks;
    end.offset = 0;
    tr.events.push_back(end);
    tr.endTick = noteTicks;
  }
  seq.trackBits = 0xFFu;
  snes::SpcExportOptions options{};
  options.title = "ff5noise one note";
  auto exported = snes::exportFf5Spc(seq, snapshot.value, options);
  if (!exported.ok()) {
    std::printf("onenote: the FF5 writer refused the model (%s)\n", exported.error.detail.c_str());
    return 74;
  }
  std::ofstream file(out, std::ios::binary);
  file.write(reinterpret_cast<const char*>(exported.value.spc.data()),
             static_cast<std::streamsize>(exported.value.spc.size()));
  std::printf("onenote: wrote %s (%zu bytes, %d track(s), %d note(s), %d event(s)); note key %d tick 0 "
              "duration %d, envelope from the row (no envelope events), no effects\n",
              out.string().c_str(), exported.value.spc.size(), exported.value.tracksWritten,
              exported.value.notesWritten, exported.value.eventsWritten, noteTemplate.key, noteTicks);
  return 0;
}

// `rebase <in.spc> <out.spc>`: decode a snapshot to the model and RE-EXPORT it on 8Cetra's own supplied FF5
// reference base instead of the base it was built on. Tests whether the one-note file's start-of-song fade-in
// comes from the BASE snapshot it was written onto (the user's file) rather than from the stream itself.
int rebaseMode(const fs::path& in, const fs::path& out) {
  namespace snes = akseq::codec::snes;
  const auto bytes = readAll(in);
  auto decoded = snes::decodeFf5SpcToFf7(bytes);
  if (!decoded.ok()) {
    std::printf("rebase: decode failed (%s)\n", decoded.error.detail.c_str());
    return 71;
  }
  const auto base = snes::suppliedSnesExportBase("ff5");
  if (base.empty()) {
    std::printf("rebase: no supplied FF5 base\n");
    return 72;
  }
  snes::SpcExportOptions options{};
  options.title = "ff5noise one note";
  auto exported = snes::exportSnesSpc("ff5", decoded.value, base, options);
  if (!exported.ok()) {
    std::printf("rebase: the FF5 writer refused (%s)\n", exported.error.detail.c_str());
    return 73;
  }
  std::ofstream file(out, std::ios::binary);
  file.write(reinterpret_cast<const char*>(exported.value.spc.data()),
             static_cast<std::streamsize>(exported.value.spc.size()));
  std::printf("rebase: wrote %s (%zu bytes, %d track(s), %d note(s)) on the supplied base\n",
              out.string().c_str(), exported.value.spc.size(), exported.value.tracksWritten,
              exported.value.notesWritten);
  return 0;
}

int main(int argc, char** argv) {
  if (argc >= 4 && std::string(argv[1]) == "rebase") {
    return rebaseMode(argv[2], argv[3]);
  }
  if (argc >= 4 && std::string(argv[1]) == "onenote") {
    return oneNoteMode(argv[2], argv[3], argc >= 5 ? std::atoi(argv[4]) : 384);
  }
  if (argc >= 3 && std::string(argv[1]) == "bank5") {
    return bank5Mode(argv[2]);
  }
  if (argc >= 5 && std::string(argv[1]) == "dump") {
    return dumpMode(argv[3], std::atoi(argv[4]));
  }
  if (argc >= 5 && std::string(argv[1]) == "geom") {
    return geomMode(argv[3], std::atoi(argv[4]), argc >= 6 ? fs::path(argv[5]) : fs::path());
  }
  if (argc >= 3 && std::string(argv[1]) == "echo") {
    return echoMode(argv[2]);
  }
  if (argc >= 5 && std::string(argv[1]) == "brr") {
    return brrMode(argv[2], static_cast<std::size_t>(std::strtoul(argv[3], nullptr, 0)),
                   static_cast<std::size_t>(std::strtoul(argv[4], nullptr, 0)));
  }
  if (argc >= 7 && std::string(argv[1]) == "sustain") {
    return sustainMode(argv[2], std::atoi(argv[3]), std::atoi(argv[4]), std::atoi(argv[5]), argv[6]);
  }
  if (argc >= 3 && std::string(argv[1]) == "sfx3") {
    return sfx3Mode(argv[2], argc >= 4 ? argv[3] : ".");
  }
  if (argc >= 4 && std::string(argv[1]) == "inspect") {
    return inspectMode(argv[2], argv[3]);
  }
  if (argc >= 6 && std::string(argv[1]) == "wav") {
    return wavMode(argv[2], argv[3], std::atoi(argv[4]), argv[5],
                   argc >= 7 ? std::atoi(argv[6]) : 20);
  }
  const bool verbose = argc > 1 && std::string(argv[1]) == "-v";
  int failures = 0;

  // ---- ROUTING CENSUS ---------------------------------------------------------------------------
  for (const char* dir : {AKSEQ_FF4_DIR, AKSEQ_FF5_DIR}) {
    const auto files = spcFiles(dir);
    if (files.empty()) {
      std::printf("SKIP route census: no snapshots in %s\n", dir);
      continue;
    }
    const std::string want = std::string(dir).find("FF4") != std::string::npos ? "ff4" : "ff5";
    std::map<std::string, int> counts;
    for (const auto& f : files) {
      const std::string r = routeFor(readAll(f));
      ++counts[r];
      if (r != want && verbose) std::printf("  route %s -> %s\n", f.filename().string().c_str(), r.c_str());
    }
    std::printf("route census %s (%zu files):", dir, files.size());
    for (const auto& [k, v] : counts) std::printf(" %s=%d", k.c_str(), v);
    std::printf("\n");
    // NO SNAPSHOT OF THIS GAME MAY LAND IN ANOTHER FAMILY (a refusal is allowed: FF5SNES carries one
    // deliberately bogus all-zero-pointer file), and the family's DEFAULT OUTPUT DRIVER is its own writer --
    // the same `outputTargetForSource` call the Song List's row suggestion and `outputTargetForLoadedSong`
    // make. The 2026-11-08 defect was the Song List skipping FF4 entirely and leaving the combo on ff7.
    for (const auto& [k, v] : counts) {
      if (k != want && k != "refused") {
        std::printf("FAIL  %d snapshot(s) of %s route to '%s'\n", v, want.c_str(), k.c_str());
        ++failures;
      }
    }
    const akseq::driver::OutputDriver* target = akseq::driver::outputTargetForSource(want);
    const std::string targetId = target != nullptr ? std::string(target->id()) : std::string("(none)");
    std::printf("default output driver for %s: %s\n", want.c_str(), targetId.c_str());
    if (targetId != want) ++failures;
  }

  // ---- FF4: SPC route vs ROM route ---------------------------------------------------------------
  {
    const fs::path romPath = firstWithExtension(AKSEQ_FF4_DIR, ".sfc");
    const auto files = spcFiles(AKSEQ_FF4_DIR);
    if (romPath.empty() || files.empty()) {
      std::printf("SKIP ff4: no ROM or no snapshots\n");
    } else {
      const auto rom = readAll(romPath);
      const auto songs = snes::listSnesSongs(rom);
      std::string romDetail;
      auto romBank = akseq::play::buildFf4BankForImport(rom, {}, &romDetail);
      // ROM ROUTE: the conversion `openSnesSong` runs with Replace Soundbank on (the FF4 bank plays).
      snes::SnesConvertOptions romOpts{};
      romOpts.replaceSoundbank = true;
      std::vector<Sequence> romSeqs(songs.size());
      std::vector<bool> romOk(songs.size(), false);
      for (std::size_t i = 0; i < songs.size(); ++i) {
        auto s = snes::decodeSnesSongToFf7(rom, songs[i].index, romOpts);
        if (s.ok()) {
          romSeqs[i] = std::move(s.value);
          romOk[i] = true;
        }
      }
      std::printf("ff4 rom: %zu songs, bank %s\n", songs.size(),
                  romBank ? std::to_string(romBank->articulationCount()).c_str() : romDetail.c_str());
      std::size_t paired = 0, clean = 0;
      for (const auto& f : files) {
        const auto bytes = readAll(f);
        if (routeFor(bytes) != "ff4") continue;
        // "99 ..." FILES ARE SOUND-EFFECT CAPTURES (a one-note jingle, an empty song header), not songs of the
        // soundtrack: listed for the record, never gated.
        const bool effectDump = f.filename().string().rfind("99 ", 0) == 0;
        std::string detail;
        auto spcBank = akseq::play::buildFf4SpcBankForImport(bytes, &detail);
        snes::SnesConvertOptions spcOpts{};
        spcOpts.replaceSoundbank = spcBank != nullptr && !spcBank->empty();
        spcOpts.songId = 1;
        auto spcSeq = snes::decodeSpcToFf7(bytes, spcOpts);
        if (!spcSeq.ok() || spcBank == nullptr || spcBank->empty()) {
          std::printf("  ff4 %s: spc route failed%s\n", f.filename().string().c_str(),
                      effectDump ? " (effect capture, not gated)" : "");
          if (!effectDump) ++failures;
          continue;
        }
        // The ROM twin: the ROM song whose per-track keys match this snapshot's exactly.
        const auto spcNotes = playedNotes(spcSeq.value);
        int best = -1;
        for (std::size_t i = 0; i < songs.size(); ++i) {
          if (!romOk[i]) continue;
          const auto romNotes = playedNotes(romSeqs[i]);
          if (romNotes.size() != spcNotes.size() || romNotes.empty()) continue;
          bool same = true;
          for (std::size_t n = 0; n < romNotes.size() && same; ++n) {
            same = romNotes[n].key == spcNotes[n].key && romNotes[n].track == spcNotes[n].track;
          }
          if (same) {
            best = static_cast<int>(i);
            break;
          }
        }
        if (best < 0) {
          if (verbose) std::printf("  ff4 %s: no exact ROM twin\n", f.filename().string().c_str());
          continue;
        }
        const Compare c = compareRoutes(romSeqs[static_cast<std::size_t>(best)], *romBank, spcSeq.value,
                                        *spcBank);
        const bool ok = c.sampleMismatch == 0 && c.pitchOff == 0 && c.keyMismatch == 0;
        if (!effectDump) {
          ++paired;
          if (ok) ++clean;
        }
        if (!ok || verbose) {
          std::printf("  ff4 %-40s rom#%-3d notes %zu  sample!= %zu  pitch>10c %zu  worst %+.1f c  %s%s\n",
                      f.filename().string().c_str(), songs[static_cast<std::size_t>(best)].index, c.notes,
                      c.sampleMismatch, c.pitchOff, c.worstCents, c.firstIssue.c_str(),
                      effectDump ? "  (effect capture, not gated)" : "");
        }
      }
      std::printf("ff4 spc-vs-rom: %zu paired, %zu clean\n", paired, clean);
      if (clean != paired) ++failures;
    }
  }

  // ---- FF5: SPC route vs ROM route ---------------------------------------------------------------
  {
    const fs::path romPath = firstWithExtension(AKSEQ_FF5_DIR, ".sfc");
    const auto files = spcFiles(AKSEQ_FF5_DIR);
    if (romPath.empty() || files.empty()) {
      std::printf("SKIP ff5: no ROM or no snapshots\n");
    } else {
      const auto rom = readAll(romPath);
      std::size_t paired = 0, clean = 0;
      for (std::size_t i = 0; i < snes::kFf5RomSongs.size(); ++i) {
        const auto& song = snes::kFf5RomSongs[i];
        const std::string title(song.title);
        fs::path spcPath;
        for (const auto& f : files) {
          if (fileIsSong(f, title)) {
            spcPath = f;
            break;
          }
        }
        if (spcPath.empty()) continue;
        const auto spcBytes = readAll(spcPath);
        auto synth = snes::buildFf5SpcFromRom(rom, song);
        if (!synth.ok()) continue;
        // BOTH ROUTES, exactly as `openSpcBytes` runs them: per-game bank first (needs the cartridge),
        // then the snapshot's slot bank; convert with sample ids as programs since the bank was replaced.
        auto run = [&](const std::vector<std::uint8_t>& image, std::span<const std::uint8_t> romSpan,
                       std::shared_ptr<const AkaoBank>& bank, Sequence& seq, std::string& detail) -> bool {
          bank = akseq::play::akaoSnesBankForImport("ff5", romSpan, image, title.c_str(), &detail);
          if (bank == nullptr || bank->empty()) {
            bank = akseq::play::buildSnesSpcSlotBankForImport(image, &detail);
          }
          if (bank == nullptr || bank->empty()) return false;
          auto decoded = snes::decodeFf5SpcSong(image);
          if (!decoded.ok()) return false;
          snes::Ff5ConvertOptions opts{};
          opts.songSampleIds = decoded.value.sampleIds;
          opts.convertSwellsToExpressionFade = true;
          opts.useSampleIdsAsPrograms = true;
          auto converted = snes::convertFf5SongToFf7(decoded.value, opts);
          if (!converted.ok()) return false;
          seq = std::move(converted.value);
          return true;
        };
        std::shared_ptr<const AkaoBank> romBank, spcBank;
        Sequence romSeq, spcSeq;
        std::string romDetail, spcDetail;
        if (!run(*synth, rom, romBank, romSeq, romDetail) || !run(spcBytes, {}, spcBank, spcSeq, spcDetail)) {
          std::printf("  ff5 %s: a route failed (rom: %s | spc: %s)\n", spcPath.filename().string().c_str(),
                      romDetail.c_str(), spcDetail.c_str());
          ++failures;
          continue;
        }
        ++paired;
        const Compare c = compareRoutes(romSeq, *romBank, spcSeq, *spcBank, /*residentIsNote=*/true);
        const bool ok = c.sampleMismatch == 0 && c.pitchOff == 0 && c.keyMismatch == 0;
        if (ok) ++clean;
        if (!ok || verbose || c.residentSampleNotes > 0) {
          std::printf("  ff5 %-40s notes %zu  key!= %zu  sample!= %zu (resident-slot notes %zu)  pitch>10c %zu  "
                      "mean %+.1f worst %+.1f c  %s\n",
                      spcPath.filename().string().c_str(), c.notes, c.keyMismatch, c.sampleMismatch,
                      c.residentSampleNotes, c.pitchOff,
                      c.notes ? c.sumCents / static_cast<double>(c.notes) : 0.0, c.worstCents,
                      c.firstIssue.c_str());
        }
      }
      std::printf("ff5 spc-vs-rom: %zu paired, %zu clean\n", paired, clean);
      if (clean != paired) ++failures;
    }
  }

  std::printf("%s\n", failures == 0 ? "PASS" : "FAIL");
  return failures == 0 ? 0 : 1;
}
