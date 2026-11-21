// Akao Sequencer — tools/gc_render: render one GameCube/Wii JAudio song of an extracted tree to a WAV through the
// shipping codec and engine. This is the measurement seam behind tools/gc_reference_compare.py: it takes the same
// path the application does (buildSetFromDirectory -> importGcSong -> scheduleFromHub -> GcDspRenderer) and writes
// 16-bit stereo at the audio rate, so a downloaded reference can be compared with the product's own output.
//
// usage: gc_render --set <tree> --song <name-or-index> --seconds <n> --out <wav> [--dry] [--room] [--rate 44100]
//
// Exit codes: 0 rendered, 2 usage, 3 the set/song could not be opened (the reason is printed).
#include "akseq/codec/gc/gc_audio_archive.h"
#include "akseq/codec/gc/gc_container.h"
#include "akseq/codec/gc/gc_import.h"
#include "akseq/codec/gc/gc_jai.h"
#include "akseq/codec/gc/gc_jai_seq.h"
#include "akseq/codec/gc/gc_jai_song.h"
#include "akseq/codec/gc/gc_set.h"
#include "akseq/codec/gc/gc_stream.h"
#include "akseq/play/gc_engine.h"
#include "akseq/play/gc_stream_song.h"
#include "akseq/play/hub_schedule.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <numeric>
#include <string>
#include <vector>

namespace {

// A STANDARD MIDI FILE from a decoded JAI sequence. This exists so a Super Mario Galaxy cue can be HEARD before the
// SMR.szs JAS2 bank reader lands: the notes, velocities, durations, tempo and program numbers are the sequence's own
// (docs/194 §194.23); only the sound source is a GM approximation of the E3 program. Format 1, one MIDI track per
// JAI track with notes, channel = track index modulo 16.
void writeMidiFile(const std::string& path, const akseq::codec::gc::JaiSequence& sequence) {
  const auto vlq = [](std::uint32_t value, std::vector<std::uint8_t>& out) {
    std::uint8_t buffer[5] = {};
    int count = 0;
    buffer[count++] = static_cast<std::uint8_t>(value & 0x7F);
    while ((value >>= 7) != 0) buffer[count++] = static_cast<std::uint8_t>((value & 0x7F) | 0x80);
    for (int i = count - 1; i >= 0; --i) out.push_back(buffer[i]);
  };
  const auto be16 = [](std::uint16_t v, std::vector<std::uint8_t>& out) {
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
  };
  const auto be32 = [](std::uint32_t v, std::vector<std::uint8_t>& out) {
    out.push_back(static_cast<std::uint8_t>(v >> 24));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
  };
  const std::uint16_t ppqn = sequence.timebase != 0 ? sequence.timebase : 120;
  std::vector<const akseq::codec::gc::JaiSeqTrack*> withNotes;
  for (const auto& track : sequence.tracks) {
    if (!track.notes.empty()) withNotes.push_back(&track);
  }
  std::vector<std::uint8_t> file = {'M', 'T', 'h', 'd'};
  be32(6, file);
  be16(1, file);  // format 1
  be16(static_cast<std::uint16_t>(withNotes.size() + 1), file);
  be16(ppqn, file);
  // Track 0: tempo.
  std::vector<std::uint8_t> meta;
  if (sequence.tempo != 0) {
    const std::uint32_t micros = 60000000u / sequence.tempo;
    vlq(0, meta);
    meta.push_back(0xFF);
    meta.push_back(0x51);
    meta.push_back(0x03);
    meta.push_back(static_cast<std::uint8_t>((micros >> 16) & 0xFF));
    meta.push_back(static_cast<std::uint8_t>((micros >> 8) & 0xFF));
    meta.push_back(static_cast<std::uint8_t>(micros & 0xFF));
  }
  vlq(0, meta);
  meta.push_back(0xFF);
  meta.push_back(0x2F);
  meta.push_back(0x00);
  file.insert(file.end(), {'M', 'T', 'r', 'k'});
  be32(static_cast<std::uint32_t>(meta.size()), file);
  file.insert(file.end(), meta.begin(), meta.end());
  for (std::size_t index = 0; index < withNotes.size(); ++index) {
    const auto& track = *withNotes[index];
    const std::uint8_t channel = static_cast<std::uint8_t>(index % 16);
    struct Event {
      std::uint32_t tick = 0;
      bool on = false;
      std::uint8_t key = 0;
      std::uint8_t velocity = 0;
      std::uint8_t program = 0;
      bool programChange = false;
    };
    std::vector<Event> events;
    std::uint8_t lastProgram = 0xFF;
    for (const auto& note : track.notes) {
      if (note.program != lastProgram) {
        Event pc;
        pc.tick = note.startTick;
        pc.programChange = true;
        pc.program = static_cast<std::uint8_t>(note.program & 0x7F);
        events.push_back(pc);
        lastProgram = pc.program;
      }
      Event on;
      on.tick = note.startTick;
      on.on = true;
      on.key = static_cast<std::uint8_t>(note.pitch & 0x7F);
      on.velocity = static_cast<std::uint8_t>(note.velocity & 0x7F);
      events.push_back(on);
      Event off;
      off.tick = note.startTick + std::max<std::uint32_t>(1, note.durationTicks);
      off.key = on.key;
      events.push_back(off);
    }
    std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      if (a.programChange != b.programChange) return a.programChange;
      return a.on && !b.on;  // note offs before note ons at the same tick
    });
    std::vector<std::uint8_t> body;
    std::uint32_t previous = 0;
    for (const Event& event : events) {
      vlq(event.tick - previous, body);
      previous = event.tick;
      if (event.programChange) {
        body.push_back(static_cast<std::uint8_t>(0xC0 | channel));
        body.push_back(event.program);
      } else if (event.on) {
        body.push_back(static_cast<std::uint8_t>(0x90 | channel));
        body.push_back(event.key);
        body.push_back(event.velocity);
      } else {
        body.push_back(static_cast<std::uint8_t>(0x80 | channel));
        body.push_back(event.key);
        body.push_back(0x00);
      }
    }
    vlq(0, body);
    body.push_back(0xFF);
    body.push_back(0x2F);
    body.push_back(0x00);
    file.insert(file.end(), {'M', 'T', 'r', 'k'});
    be32(static_cast<std::uint32_t>(body.size()), file);
    file.insert(file.end(), body.begin(), body.end());
  }
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
}


void usage() {
  std::fprintf(stderr,
               "usage: gc_render --set <tree|gcset> --song <name-or-index> --seconds <n> --out <wav>\n"
               "                 [--dry] [--room] [--rate 44100]\n"
               "       gc_render --stream <file.ast> --seconds <n> --out <wav>\n");
}

std::string lower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
}

bool writeWav(const std::string& path, const std::vector<float>& left, const std::vector<float>& right,
              unsigned rate) {
  std::ofstream out(path, std::ios::binary);
  if (!out) return false;
  const auto u32 = [&](std::uint32_t value) {
    const char bytes[4] = {static_cast<char>(value & 0xFF), static_cast<char>((value >> 8) & 0xFF),
                           static_cast<char>((value >> 16) & 0xFF), static_cast<char>((value >> 24) & 0xFF)};
    out.write(bytes, 4);
  };
  const auto u16 = [&](std::uint16_t value) {
    const char bytes[2] = {static_cast<char>(value & 0xFF), static_cast<char>((value >> 8) & 0xFF)};
    out.write(bytes, 2);
  };
  const std::uint32_t dataBytes = static_cast<std::uint32_t>(left.size() * 4);
  out.write("RIFF", 4);
  u32(36 + dataBytes);
  out.write("WAVEfmt ", 8);
  u32(16);
  u16(1);  // PCM
  u16(2);  // stereo
  u32(rate);
  u32(rate * 4);
  u16(4);
  u16(16);
  out.write("data", 4);
  u32(dataBytes);
  for (std::size_t i = 0; i < left.size(); ++i) {
    const auto sample = [](float value) {
      return static_cast<std::int16_t>(std::clamp(value, -1.0F, 1.0F) * 32767.0F);
    };
    const std::int16_t l = sample(left[i]);
    const std::int16_t r = sample(right[i]);
    out.write(reinterpret_cast<const char*>(&l), 2);
    out.write(reinterpret_cast<const char*>(&r), 2);
  }
  return out.good();
}

}  // namespace

int main(int argc, char** argv) {
  std::string setPath;
  std::string song;
  std::string outPath;
  std::string streamPath;
  std::string streamSongPath;
  std::string listStreamsPath;
  std::string setInfoPath;
  std::string discFilesPath;
  std::string readDiscImage;
  std::string readDiscPath;
  std::string readDiscOut;
  std::string listRarcPath;
  std::string jaiInfoPath;
  int jaiBankId = 0;
  std::string jaiSeqPath;
  akseq::codec::gc::JaiSeqDialect jaiDialect = akseq::codec::gc::JaiSeqDialect::V1;
  std::string smgMidiDir;
  std::string jaiInstAaf;
  int jaiInstBank = -1;
  int jaiInstProgram = -1;
  std::string jaiSongAaf;
  std::string jaiSongSeq;
  std::string jaiAwDir;
  std::string extractRarcPath;
  std::string extractRarcDir;
  std::string jaiWaveAaf;
  std::string jaiWaveAw;
  std::string jaiWaveOut;
  int jaiWaveAwId = -1;
  int jaiWaveId = -1;
  std::string dumpBms;
  std::string dumpBmsDir;
  double seconds = 30.0;
  unsigned rate = 44100;
  bool dry = false;
  bool room = false;
  double master = -1.0;
  double auxSend = -1.0;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    const auto value = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
    if (arg == "--set") {
      setPath = value();
    } else if (arg == "--song") {
      song = value();
    } else if (arg == "--stream") {
      streamPath = value();
    } else if (arg == "--stream-song") {
      streamSongPath = value();
    } else if (arg == "--list-streams") {
      listStreamsPath = value();
    } else if (arg == "--set-info") {
      setInfoPath = value();
    } else if (arg == "--list-disc-files") {
      discFilesPath = value();
    } else if (arg == "--read-disc-file") {
      readDiscImage = value();
      readDiscPath = value();
      readDiscOut = value();
    } else if (arg == "--list-rarc") {
      listRarcPath = value();
    } else if (arg == "--jai-info") {
      jaiInfoPath = value();
    } else if (arg == "--jai-bank-id") {
      jaiBankId = std::atoi(value().c_str());
    } else if (arg == "--smg-midi-dir") {
      smgMidiDir = value();
    } else if (arg == "--jai-inst") {
      jaiInstAaf = value();
      jaiInstBank = std::atoi(value().c_str());
      jaiInstProgram = std::atoi(value().c_str());
    } else if (arg == "--v2") {
      jaiDialect = akseq::codec::gc::JaiSeqDialect::V2;
    } else if (arg == "--jai-seq") {
      jaiSeqPath = value();
    } else if (arg == "--jai-song") {
      jaiSongAaf = value();
      jaiSongSeq = value();
    } else if (arg == "--aw-dir") {
      jaiAwDir = value();
    } else if (arg == "--extract-rarc") {
      extractRarcPath = value();
      extractRarcDir = value();
    } else if (arg == "--jai-wave") {
      jaiWaveAaf = value();
      jaiWaveAw = value();
      jaiWaveAwId = std::atoi(value().c_str());
      jaiWaveId = std::atoi(value().c_str());
      jaiWaveOut = value();
    } else if (arg == "--seconds") {
      seconds = std::atof(value().c_str());
    } else if (arg == "--out") {
      outPath = value();
    } else if (arg == "--dump-bms") {
      dumpBms = value();
    } else if (arg == "--dump-bms-dir") {
      dumpBmsDir = value();
    } else if (arg == "--rate") {
      rate = static_cast<unsigned>(std::atoi(value().c_str()));
    } else if (arg == "--dry") {
      dry = true;
    } else if (arg == "--room") {
      room = true;
    } else if (arg == "--aux-send") {
      auxSend = std::atof(value().c_str());
    } else if (arg == "--master") {
      master = std::atof(value().c_str());
    } else {
      usage();
      return 2;
    }
  }
  const bool dumpingAll = !dumpBmsDir.empty();
  if (!jaiSongAaf.empty()) {
    std::ifstream aafIn(jaiSongAaf, std::ios::binary);
    std::ifstream seqIn(jaiSongSeq, std::ios::binary);
    if (!aafIn || !seqIn || jaiAwDir.empty() || outPath.empty()) {
      std::fprintf(stderr, "jai song: needs the aaf, the sequence, --aw-dir and --out\n");
      return 3;
    }
    std::vector<std::uint8_t> aafBytes((std::istreambuf_iterator<char>(aafIn)), std::istreambuf_iterator<char>());
    std::vector<std::uint8_t> seqBytes((std::istreambuf_iterator<char>(seqIn)), std::istreambuf_iterator<char>());
    auto parsedAaf = akseq::codec::gc::parseJaiAaf(aafBytes);
    if (!parsedAaf.ok()) {
      std::fprintf(stderr, "jai song: %s\n", parsedAaf.error.detail.c_str());
      return 3;
    }
    auto parsedSeq = akseq::codec::gc::parseJaiSequence(seqBytes);
    if (!parsedSeq.ok()) {
      std::fprintf(stderr, "jai song: %s\n", parsedSeq.error.detail.c_str());
      return 3;
    }
    std::map<std::string, std::vector<std::uint8_t>> awCache;
    const auto provider = [&](const std::string& awFile) -> akseq::codec::gc::Result<std::span<const std::uint8_t>> {
      auto cached = awCache.find(awFile);
      if (cached == awCache.end()) {
        std::ifstream in(std::filesystem::path(jaiAwDir) / awFile, std::ios::binary);
        if (!in) {
          return {.error = {.code = akseq::base::Code::Io, .detail = "cannot open " + awFile}};
        }
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        cached = awCache.emplace(awFile, std::move(bytes)).first;
      }
      return {.value = std::span<const std::uint8_t>(cached->second.data(), cached->second.size())};
    };
    auto built = akseq::codec::gc::buildJaiSong(parsedAaf.value, parsedSeq.value, provider);
    if (!built.ok()) {
      std::fprintf(stderr, "jai song: %s\n", built.error.detail.c_str());
      return 3;
    }
    for (const auto& line : built.value.report) std::printf("  %s\n", line.c_str());
    akseq::play::GcDspEngineConfig config;
    config.sampleRate = rate;
    config.maxVoices = 32;
    config.material = std::make_shared<akseq::play::GcNativeMaterial>(std::move(built.value.material));
    config.auxReverb = !dry;
    if (master >= 0.0) config.masterVolume = master;
    akseq::play::GcDspRenderer renderer(config);
    std::string error;
    if (!renderer.configureFromPlan(built.value.schedule, &error)) {
      std::fprintf(stderr, "jai song engine: %s\n", error.c_str());
      return 3;
    }
    const std::size_t frames = static_cast<std::size_t>(seconds * static_cast<double>(rate));
    std::vector<float> left(frames, 0.0F);
    std::vector<float> right(frames, 0.0F);
    for (std::size_t at = 0; at < frames; at += 1024) {
      const std::size_t count = std::min<std::size_t>(1024, frames - at);
      renderer.render(left.data() + at, right.data() + at, count);
    }
    const auto status = renderer.status();
    double peak = 0.0;
    double energy = 0.0;
    for (std::size_t i = 0; i < frames; ++i) {
      peak = std::max(peak, static_cast<double>(std::max(std::abs(left[i]), std::abs(right[i]))));
      energy += static_cast<double>(left[i]) * left[i];
    }
    std::printf("jai song engine: %zu note(s) started, peak %.3f, rms %.4f\n", status.notesStarted, peak,
                std::sqrt(energy / static_cast<double>(std::max<std::size_t>(1, frames))));
    if (!writeWav(outPath, left, right, rate)) {
      std::fprintf(stderr, "out: cannot write %s\n", outPath.c_str());
      return 3;
    }
    std::printf("wrote %s (%.2f s, %u Hz stereo)\n", outPath.c_str(), seconds, rate);
    return 0;
  }
  if (!extractRarcPath.empty()) {
    std::ifstream in(extractRarcPath, std::ios::binary);
    if (!in) {
      std::fprintf(stderr, "rarc: cannot open %s\n", extractRarcPath.c_str());
      return 3;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto members = akseq::codec::gc::readRarc(bytes);
    if (!members.ok()) {
      std::fprintf(stderr, "rarc: %s\n", members.error.detail.c_str());
      return 3;
    }
    std::filesystem::create_directories(extractRarcDir);
    std::size_t written = 0;
    for (const auto& member : members.value) {
      std::filesystem::path name = std::filesystem::path(member.path).filename();
      if (name.empty()) continue;
      std::ofstream out(std::filesystem::path(extractRarcDir) / name, std::ios::binary);
      out.write(reinterpret_cast<const char*>(member.bytes.data()), static_cast<std::streamsize>(member.bytes.size()));
      ++written;
    }
    std::printf("extracted %zu member(s) to %s\n", written, extractRarcDir.c_str());
    return 0;
  }
  if (!jaiSeqPath.empty()) {
    std::ifstream in(jaiSeqPath, std::ios::binary);
    if (!in) {
      std::fprintf(stderr, "jai seq: cannot open %s\n", jaiSeqPath.c_str());
      return 3;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto parsed = akseq::codec::gc::parseJaiSequence(bytes, jaiDialect, 4000000);
    if (!parsed.ok()) {
      std::fprintf(stderr, "jai seq: %s\n", parsed.error.detail.c_str());
      return 3;
    }
    std::printf("%s: tempo %u, timebase %u, %zu track(s), %u ticks (%.2f s at 32000 Hz)\n", jaiSeqPath.c_str(),
                parsed.value.tempo, parsed.value.timebase, parsed.value.tracks.size(), parsed.value.lengthTicks,
                parsed.value.tempo != 0 && parsed.value.timebase != 0
                    ? static_cast<double>(parsed.value.lengthTicks) * 60.0 /
                          (parsed.value.tempo * parsed.value.timebase)
                    : 0.0);
    for (const auto& line : parsed.value.report) std::printf("  %s\n", line.c_str());
    for (const auto& track : parsed.value.tracks) {
      std::printf("  track %u: %zu note(s), %zu control(s), end %u, bank %u program %u\n", track.id,
                  track.notes.size(), track.controls.size(), track.endTick, track.bank, track.program);
      for (std::size_t i = 0; i < std::min<std::size_t>(track.notes.size(), 4); ++i) {
        const auto& note = track.notes[i];
        std::printf("    note %zu: tick %u dur %u pitch %u vel %u bank %u prog %u voice %u\n", i, note.startTick,
                    note.durationTicks, note.pitch, note.velocity, note.bank, note.program, note.voice);
      }
    }
    return 0;
  }
  if (!jaiInstAaf.empty()) {
    std::ifstream in(jaiInstAaf, std::ios::binary);
    if (!in) {
      std::fprintf(stderr, "jai-inst: cannot open %s\n", jaiInstAaf.c_str());
      return 3;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto aaf = akseq::codec::gc::parseJaiAaf(bytes);
    if (!aaf.ok()) {
      std::fprintf(stderr, "jai-inst: %s\n", aaf.error.detail.c_str());
      return 3;
    }
    for (const auto& bank : aaf.value.banks) {
      if (jaiInstBank >= 0 && static_cast<int>(bank.wsysId) != jaiInstBank) continue;
      std::printf("bank id %u: %zu instrument(s)\n", bank.wsysId, bank.instruments.size());
      for (std::size_t program = 0; program < bank.instruments.size(); ++program) {
        if (jaiInstProgram >= 0 && static_cast<int>(program) != jaiInstProgram) continue;
        const auto& inst = bank.instruments[program];
        if (!inst.present) continue;
        std::printf("  program %zu: %zu key region(s), volume %.3f\n", program, inst.regions.size(),
                    static_cast<double>(inst.volume));
        for (std::size_t r = 0; r < std::min<std::size_t>(inst.regions.size(), 4); ++r) {
          const auto& region = inst.regions[r];
          for (std::size_t v = 0; v < std::min<std::size_t>(region.keys.size(), 3); ++v) {
            const auto& key = region.keys[v];
            std::printf("    key<=%u vel<=%u: aw %d wave %d volume %.3f pitch %.3f\n",
                        static_cast<unsigned>(region.maxKey), static_cast<unsigned>(key.maxVel),
                        static_cast<int>(key.awId), static_cast<int>(key.waveId),
                        static_cast<double>(key.volume), static_cast<double>(key.pitch));
          }
        }
      }
    }
    return 0;
  }
  if (!smgMidiDir.empty()) {
    std::size_t written = 0;
    std::size_t failed = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(smgMidiDir, ec)) {
      if (!entry.is_regular_file() || entry.path().extension() != ".bms") continue;
      std::ifstream in(entry.path(), std::ios::binary);
      if (!in) continue;
      std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      auto parsed = akseq::codec::gc::parseJaiSequence(bytes, akseq::codec::gc::JaiSeqDialect::V2, 4000000);
      if (!parsed.ok()) {
        std::fprintf(stderr, "smg-midi: %s: %s\n", entry.path().string().c_str(), parsed.error.detail.c_str());
        ++failed;
        continue;
      }
      std::filesystem::path out = entry.path();
      out.replace_extension(".mid");
      writeMidiFile(out.string(), parsed.value);
      std::size_t notes = 0;
      for (const auto& track : parsed.value.tracks) notes += track.notes.size();
      std::printf("%s: tempo %u, ppqn %u, %zu track(s), %zu note(s) -> %s\n", entry.path().filename().string().c_str(),
                  parsed.value.tempo, parsed.value.timebase, parsed.value.tracks.size(), notes, out.string().c_str());
      ++written;
    }
    std::printf("smg-midi: wrote %zu MIDI file(s), %zu failure(s)\n", written, failed);
    return failed == 0 ? 0 : 1;
  }
  if (!jaiWaveAaf.empty()) {
    std::ifstream aafIn(jaiWaveAaf, std::ios::binary);
    std::ifstream awIn(jaiWaveAw, std::ios::binary);
    if (!aafIn || !awIn) {
      std::fprintf(stderr, "jai wave: cannot open the aaf or the .aw file\n");
      return 3;
    }
    std::vector<std::uint8_t> aafBytes((std::istreambuf_iterator<char>(aafIn)), std::istreambuf_iterator<char>());
    std::vector<std::uint8_t> awBytes((std::istreambuf_iterator<char>(awIn)), std::istreambuf_iterator<char>());
    auto parsed = akseq::codec::gc::parseJaiAaf(aafBytes);
    if (!parsed.ok()) {
      std::fprintf(stderr, "jai wave: %s\n", parsed.error.detail.c_str());
      return 3;
    }
    const akseq::codec::gc::JaiWaveInfo* found = nullptr;
    for (const auto& wave : parsed.value.waves) {
      if (static_cast<int>(wave.awId) == jaiWaveAwId && static_cast<int>(wave.waveId) == jaiWaveId) {
        found = &wave;
        break;
      }
    }
    if (found == nullptr) {
      std::fprintf(stderr, "jai wave: no wave aw=%d id=%d\n", jaiWaveAwId, jaiWaveId);
      return 3;
    }
    auto pcm = akseq::codec::gc::decodeJaiWave(*found, awBytes);
    if (!pcm.ok()) {
      std::fprintf(stderr, "jai wave: %s\n", pcm.error.detail.c_str());
      return 3;
    }
    std::vector<float> left(pcm.value.size());
    for (std::size_t i = 0; i < pcm.value.size(); ++i) left[i] = static_cast<float>(pcm.value[i]) / 32768.0F;
    const unsigned rate = static_cast<unsigned>(found->sampleRate > 0 ? found->sampleRate : 32000.0F);
    if (!writeWav(jaiWaveOut, left, left, rate)) {
      std::fprintf(stderr, "jai wave: cannot write %s\n", jaiWaveOut.c_str());
      return 3;
    }
    std::printf("jai wave %s aw=%u wave=%u: fmt=%u key=%u %.0f Hz loop=%d %u..%u, %zu samples (%.2f s) -> %s\n",
                found->awFile.c_str(), found->awId, found->waveId, found->format, found->baseKey, found->sampleRate,
                found->looped ? 1 : 0, found->loopStart, found->loopEnd, pcm.value.size(),
                static_cast<double>(pcm.value.size()) / rate, jaiWaveOut.c_str());
    return 0;
  }
  if (!jaiInfoPath.empty()) {
    std::ifstream in(jaiInfoPath, std::ios::binary);
    if (!in) {
      std::fprintf(stderr, "jai: cannot open %s\n", jaiInfoPath.c_str());
      return 3;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto parsed = akseq::codec::gc::parseJaiAaf(bytes);
    if (!parsed.ok()) {
      std::fprintf(stderr, "jai: %s\n", parsed.error.detail.c_str());
      return 3;
    }
    std::printf("jai: %zu bank(s), %zu wave(s)\n", parsed.value.banks.size(), parsed.value.waves.size());
    for (std::size_t i = 0; i < std::min<std::size_t>(parsed.value.banks.size(), 4); ++i) {
      const auto& bank = parsed.value.banks[i];
      std::size_t present = 0;
      std::size_t regions = 0;
      for (const auto& inst : bank.instruments) {
        if (inst.present) ++present;
        regions += inst.regions.size();
      }
      std::printf("  bank %zu: id %u (aaf record %u), %zu instrument(s), %zu key region(s)\n", i, bank.wsysId,
                  bank.aafId, present, regions);
    }
    for (std::size_t i = 0; i < parsed.value.waves.size(); ++i) {
      const auto& wave = parsed.value.waves[i];
      std::printf("  wave %zu: wsys=%u %s aw=%u wave=%u fmt=%u key=%u rate=%.0f loop=%d %u..%u samples=%u data=%u+%u\n",
                  i, wave.wsysId, wave.awFile.c_str(), wave.awId, wave.waveId, wave.format, wave.baseKey,
                  wave.sampleRate, wave.looped ? 1 : 0, wave.loopStart, wave.loopEnd, wave.sampleCount,
                  wave.dataOffset, wave.dataSize);
    }
    {
      std::map<std::uint32_t, std::size_t> wsysCounts;
      for (const auto& wave : parsed.value.waves) ++wsysCounts[wave.wsysId];
      for (const auto& [id, count] : wsysCounts) std::printf("  wsys %u: %zu wave(s)\n", id, count);
      for (const auto& bank : parsed.value.banks) {
        std::printf("  bank aaf=%u wsys=%u\n", bank.aafId, bank.wsysId);
      }
    }
    if (!parsed.value.banks.empty()) {
      const akseq::codec::gc::JaiBank* selected = nullptr;
      for (const auto& candidate : parsed.value.banks) {
        if (candidate.wsysId == static_cast<std::uint32_t>(jaiBankId)) selected = &candidate;
      }
      if (selected == nullptr) {
        std::fprintf(stderr, "jai: no bank with id %d\n", jaiBankId);
        return 3;
      }
      const auto& bank = *selected;
      for (std::size_t i = 0; i < akseq::codec::gc::kJaiInstrumentCount; ++i) {
        const auto& inst = bank.instruments[i];
        if (!inst.present) continue;
        std::printf("  instrument %zu: %s regions=%zu vol=%.3f pitch=%.3f", i,
                    inst.percussion ? "PER2" : "INST", inst.regions.size(), inst.volume, inst.pitch);
        if (!inst.regions.empty() && !inst.regions.front().keys.empty()) {
          const auto& key = inst.regions.front().keys.front();
          std::printf(" first key maxKey=%u vel<=%u aw=%u wave=%u vol=%.3f pitch=%.3f",
                      inst.regions.front().maxKey, key.maxVel, key.awId, key.waveId, key.volume, key.pitch);
        }
        std::printf("\n");
        if (i > 12) break;
      }
    }
    return 0;
  }
  if (!listRarcPath.empty()) {
    std::ifstream in(listRarcPath, std::ios::binary);
    if (!in) {
      std::fprintf(stderr, "rarc: cannot open %s\n", listRarcPath.c_str());
      return 3;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto members = akseq::codec::gc::readRarc(bytes);
    if (!members.ok()) {
      std::fprintf(stderr, "rarc: %s\n", members.error.detail.c_str());
      return 3;
    }
    std::printf("%zu member(s):\n", members.value.size());
    for (const auto& member : members.value) {
      std::printf("  %s (%zu bytes)\n", member.path.c_str(), member.bytes.size());
    }
    return 0;
  }
  if (!readDiscImage.empty()) {
    auto bytes = akseq::codec::gc::readGcDiscFile(readDiscImage, readDiscPath);
    if (!bytes.ok()) {
      std::fprintf(stderr, "disc file: %s\n", bytes.error.detail.c_str());
      return 3;
    }
    std::ofstream out(readDiscOut, std::ios::binary);
    if (!out) {
      std::fprintf(stderr, "disc file: cannot write %s\n", readDiscOut.c_str());
      return 3;
    }
    out.write(reinterpret_cast<const char*>(bytes.value.data()), static_cast<std::streamsize>(bytes.value.size()));
    std::printf("wrote %s (%zu bytes)\n", readDiscOut.c_str(), bytes.value.size());
    return 0;
  }
  if (!discFilesPath.empty()) {
    auto listed = akseq::codec::gc::listGcDiscFiles(discFilesPath);
    if (!listed.ok()) {
      std::fprintf(stderr, "disc files: %s\n", listed.error.detail.c_str());
      return 3;
    }
    std::printf("%zu file(s):\n", listed.value.size());
    for (const auto& path : listed.value) std::printf("  %s\n", path.c_str());
    return 0;
  }
  if (!setInfoPath.empty()) {
    std::error_code ec;
    const bool directory = std::filesystem::is_directory(setInfoPath, ec);
    std::string detail;
    auto built = directory ? akseq::codec::gc::buildSetFromDirectory(setInfoPath, &detail)
                           : akseq::codec::gc::buildSetFromDiscImageFile(setInfoPath, &detail);
    if (!built.ok()) {
      std::fprintf(stderr, "set: %s\n", built.error.detail.c_str());
      return 3;
    }
    std::printf("set %s: %zu sequence(s), %zu stream(s), %zu wave archive(s)\n", setInfoPath.c_str(),
                built.value.sequences.size(), built.value.streams.size(), built.value.waveArchives.size());
    for (const auto& note : built.value.loaderNotes) std::printf("note: %s\n", note.c_str());
    for (std::size_t i = 0; i < std::min<std::size_t>(built.value.sequences.size(), 6); ++i) {
      std::printf("seq: %s (%zu bytes)\n", built.value.sequences[i].name.c_str(),
                  built.value.sequences[i].bytes.size());
    }
    for (std::size_t i = 0; i < std::min<std::size_t>(built.value.waveArchives.size(), 10); ++i) {
      std::printf("wave: %s (%zu bytes)\n", built.value.waveArchives[i].name.c_str(),
                  built.value.waveArchives[i].bytes.size());
    }
    for (std::size_t i = 0; i < std::min<std::size_t>(built.value.waveArchives.size(), 3); ++i) {
      const auto& blob = built.value.waveArchives[i].bytes;
      std::printf("wave hex %s:", built.value.waveArchives[i].name.c_str());
      for (std::size_t k = 0; k < std::min<std::size_t>(blob.size(), 32); ++k) std::printf(" %02x", blob[k]);
      std::printf("\n");
    }
    auto serialised = akseq::codec::gc::serialiseSetImage(built.value);
    if (!serialised.ok()) {
      std::fprintf(stderr, "set serialise: %s\n", serialised.error.detail.c_str());
      return 3;
    }
    auto parsed = akseq::codec::gc::parseSetImage(serialised.value);
    if (!parsed.ok()) {
      std::fprintf(stderr, "set parse: %s\n", parsed.error.detail.c_str());
      return 3;
    }
    std::printf("round-trip: %zu sequence(s), %zu stream(s)\n", parsed.value.sequences.size(),
                parsed.value.streams.size());
    for (const auto& stream : parsed.value.streams) {
      auto info = akseq::codec::gc::probeGcStream(stream.bytes);
      if (!info.ok()) {
        std::printf("  %s: invalid (%s)\n", stream.name.c_str(), info.error.detail.c_str());
        continue;
      }
      std::printf("  %s: %zu bytes, format %u, %u ch, %u Hz, %u frames\n", stream.name.c_str(), stream.bytes.size(),
                  info.value.format, info.value.channels, info.value.sampleRate, info.value.totalSamples);
    }
    return 0;
  }
  if (!listStreamsPath.empty()) {
    auto listed = akseq::codec::gc::listGcStreamsFromDirectory(listStreamsPath);
    if (!listed.ok()) {
      std::fprintf(stderr, "streams: %s\n", listed.error.detail.c_str());
      return 3;
    }
    for (const auto& document : listed.value) {
      auto info = akseq::codec::gc::probeGcStream(document.bytes);
      if (!info.ok()) {
        std::printf("%s: %zu bytes, invalid: %s\n", document.name.c_str(), document.bytes.size(),
                    info.error.detail.c_str());
        continue;
      }
      const auto& s = info.value;
      std::printf("%s: %zu bytes, format %u, %u ch, %u Hz, %u frames (%.2f s), loop=%s %u..%u\n",
                  document.name.c_str(), document.bytes.size(), s.format, s.channels, s.sampleRate,
                  s.totalSamples, static_cast<double>(s.totalSamples) / s.sampleRate,
                  s.loops ? "yes" : "no", s.loopStart, s.loopEnd);
    }
    return 0;
  }
  if (!streamSongPath.empty()) {
    if (outPath.empty() || seconds <= 0.0) {
      usage();
      return 2;
    }
    std::ifstream in(streamSongPath, std::ios::binary);
    if (!in) {
      std::fprintf(stderr, "stream: cannot open %s\n", streamSongPath.c_str());
      return 3;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto decoded = akseq::codec::gc::decodeGcStream(bytes);
    if (!decoded.ok()) {
      std::fprintf(stderr, "stream: %s\n", decoded.error.detail.c_str());
      return 3;
    }
    auto song = akseq::play::buildGcStreamSong(
        decoded.value, std::filesystem::path(streamSongPath).filename().string());
    const unsigned outRate = decoded.value.info.sampleRate != 0 ? decoded.value.info.sampleRate : rate;
    akseq::play::GcDspEngineConfig config;
    config.sampleRate = outRate;
    config.maxVoices = 8;
    config.material = std::make_shared<akseq::play::GcNativeMaterial>(std::move(song.material));
    config.auxReverb = false;
    akseq::play::GcDspRenderer renderer(config);
    std::string error;
    if (!renderer.configureFromPlan(song.schedule, &error)) {
      std::fprintf(stderr, "stream engine: %s\n", error.c_str());
      return 3;
    }
    const std::size_t frames = static_cast<std::size_t>(seconds * static_cast<double>(outRate));
    std::vector<float> left(frames, 0.0F);
    std::vector<float> right(frames, 0.0F);
    for (std::size_t at = 0; at < frames; at += 1024) {
      const std::size_t count = std::min<std::size_t>(1024, frames - at);
      renderer.render(left.data() + at, right.data() + at, count);
    }
    const auto status = renderer.status();
    double peak = 0.0;
    double energy = 0.0;
    for (std::size_t i = 0; i < frames; ++i) {
      peak = std::max(peak, static_cast<double>(std::max(std::abs(left[i]), std::abs(right[i]))));
      energy += static_cast<double>(left[i]) * left[i];
    }
    std::printf("stream-song engine: %zu note(s) started, peak %.3f, rms %.4f\n", status.notesStarted, peak,
                std::sqrt(energy / static_cast<double>(std::max<std::size_t>(1, frames))));
    if (!writeWav(outPath, left, right, outRate)) {
      std::fprintf(stderr, "out: cannot write %s\n", outPath.c_str());
      return 3;
    }
    std::printf("wrote %s (%.2f s, %u Hz stereo)\n", outPath.c_str(), seconds, outRate);
    return 0;
  }
  if (!streamPath.empty()) {
    if (outPath.empty() || seconds <= 0.0) {
      usage();
      return 2;
    }
    std::ifstream in(streamPath, std::ios::binary);
    if (!in) {
      std::fprintf(stderr, "stream: cannot open %s\n", streamPath.c_str());
      return 3;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto decoded = akseq::codec::gc::decodeGcStream(bytes);
    if (!decoded.ok()) {
      std::fprintf(stderr, "stream: %s\n", decoded.error.detail.c_str());
      return 3;
    }
    const auto& stream = decoded.value;
    const std::size_t channels = std::max<std::size_t>(1, stream.info.channels);
    std::size_t frames = stream.pcm.size() / channels;
    const std::size_t wanted = static_cast<std::size_t>(seconds * stream.info.sampleRate);
    frames = std::min(frames, wanted);
    std::vector<float> left(frames);
    std::vector<float> right(frames);
    for (std::size_t i = 0; i < frames; ++i) {
      left[i] = stream.pcm[i * channels];
      right[i] = channels > 1 ? stream.pcm[i * channels + 1] : left[i];
    }
    if (!writeWav(outPath, left, right, stream.info.sampleRate)) {
      std::fprintf(stderr, "stream: cannot write %s\n", outPath.c_str());
      return 4;
    }
    std::printf("stream: %u Hz, %u ch, %zu/%u frames (%.2f s), loop=%s %u..%u -> %s\n",
                stream.info.sampleRate, stream.info.channels, frames, stream.info.totalSamples,
                static_cast<double>(frames) / stream.info.sampleRate, stream.info.loops ? "yes" : "no",
                stream.info.loopStart, stream.info.loopEnd, outPath.c_str());
    return 0;
  }
  if (setPath.empty() || (!dumpingAll && (song.empty() || outPath.empty())) || seconds <= 0.0 || rate < 8000 ||
      rate > 192000) {
    usage();
    return 2;
  }
  // A DISC IMAGE AS WELL AS A TREE (2026-11-19): the render path only knew directories, so every measurement of a
  // disc-only source (Luigi's Mansion's RVZ) had to go through the app. The factory streams the image and stops at
  // the FST, exactly like the app's own open route.
  std::error_code setKindEc;
  auto set = std::filesystem::is_directory(setPath, setKindEc)
                 ? akseq::codec::gc::buildSetFromDirectory(setPath)
                 : akseq::codec::gc::buildSetFromDiscImageFile(setPath, nullptr);
  if (!set.ok()) {
    std::fprintf(stderr, "set: %s\n", set.error.detail.c_str());
    return 3;
  }
  if (!dumpBmsDir.empty()) {
    std::filesystem::create_directories(dumpBmsDir);
    std::size_t written = 0;
    for (const auto& document : set.value.sequences) {
      std::filesystem::path name = std::filesystem::path(document.name).filename();
      if (name.empty()) name = "document_" + std::to_string(written) + ".bms";
      std::ofstream dump(std::filesystem::path(dumpBmsDir) / name, std::ios::binary);
      dump.write(reinterpret_cast<const char*>(document.bytes.data()),
                 static_cast<std::streamsize>(document.bytes.size()));
      ++written;
    }
    std::printf("dumped %zu document(s) to %s\n", written, dumpBmsDir.c_str());
    return 0;
  }
  std::size_t index = set.value.sequences.size();
  const std::string wanted = lower(song);
  for (std::size_t i = 0; i < set.value.sequences.size(); ++i) {
    if (lower(set.value.sequences[i].name).find(wanted) != std::string::npos) {
      index = i;
      break;
    }
  }
  if (index == set.value.sequences.size()) {
    const long asIndex = std::strtol(song.c_str(), nullptr, 10);
    if (asIndex >= 0 && static_cast<std::size_t>(asIndex) < set.value.sequences.size()) {
      index = static_cast<std::size_t>(asIndex);
    }
  }
  if (index == set.value.sequences.size()) {
    std::fprintf(stderr, "song: no document matches \"%s\" (%zu document(s))\n", song.c_str(),
                 set.value.sequences.size());
    return 3;
  }
  std::printf("document: %s\n", set.value.sequences[index].name.c_str());
  if (!dumpBms.empty()) {
    std::ofstream dump(dumpBms, std::ios::binary);
    const auto& bytes = set.value.sequences[index].bytes;
    dump.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    std::printf("dumped %zu bytes to %s\n", bytes.size(), dumpBms.c_str());
  }
  // TWO IMPORTERS, ONE RENDER PATH (2026-11-19). The JAI v1 container (Super Mario Sunshine, Luigi's Mansion, the
  // Wind Waker demo) is built by `buildJaiSong`; a JAudio2 `.baa` set by `importGcSong`. Both land on a hub score plus
  // native material, so the schedule and the engine below are shared. This is what lets a disc image be MEASURED
  // (report lines + WAV) without going through the application.
  akseq::hub::HubScore score;
  std::shared_ptr<akseq::play::GcNativeMaterial> native = std::make_shared<akseq::play::GcNativeMaterial>();
  if (!set.value.jaiInit.empty()) {
    const auto aaf = akseq::codec::gc::parseJaiAaf(set.value.jaiInit);
    if (!aaf.ok()) {
      std::fprintf(stderr, "jai: %s\n", aaf.error.detail.c_str());
      return 3;
    }
    const auto sequence = akseq::codec::gc::parseJaiSequence(set.value.sequences[index].bytes);
    if (!sequence.ok()) {
      std::fprintf(stderr, "jai seq: %s\n", sequence.error.detail.c_str());
      return 3;
    }
    const auto provider = [&set](const std::string& awFile)
        -> akseq::codec::gc::Result<std::span<const std::uint8_t>> {
      for (const auto& wave : set.value.waveArchives) {
        if (wave.name == awFile) {
          return {.value = std::span<const std::uint8_t>(wave.bytes.data(), wave.bytes.size())};
        }
      }
      return {.error = {.code = akseq::base::Code::Io, .detail = "missing .aw " + awFile}};
    };
    auto built = akseq::codec::gc::buildJaiSong(aaf.value, sequence.value, provider);
    if (!built.ok()) {
      std::fprintf(stderr, "jai song: %s\n", built.error.detail.c_str());
      return 3;
    }
    for (const std::string& line : built.value.report) std::printf("  %s\n", line.c_str());
    score = std::move(built.value.score);
    native = std::make_shared<akseq::play::GcNativeMaterial>(std::move(built.value.material));
  } else {
    auto imported = akseq::codec::gc::importGcSong(set.value, index);
    if (!imported.ok()) {
      std::fprintf(stderr, "import: %s\n", imported.error.detail.c_str());
      return 3;
    }
    // The import carries the SOURCE-ENCODED samples; the engine takes decoded PCM, so build the native material the
    // same way the application does (decodeAdpcm4, loop points clamped to the decoded length).
    for (const auto& sample : imported.value.material.samples) {
      const auto pcm = akseq::codec::gc::decodeAdpcm4(sample.frames);
      if (!pcm.ok()) continue;
      akseq::play::GcNativeSample decoded;
      decoded.id = sample.id;
      decoded.pcm = std::move(pcm.value);
      decoded.looped = sample.loops && decoded.pcm.size() > 1;
      decoded.loopStart = sample.loops ? std::min<std::size_t>(sample.loopStart, decoded.pcm.size() - 1) : 0;
      decoded.loopEnd = sample.loops ? std::min<std::size_t>(sample.loopEnd, decoded.pcm.size()) : decoded.pcm.size();
      if (decoded.loopEnd <= decoded.loopStart) decoded.looped = false;
      decoded.sampleRate = sample.sampleRate;
      decoded.rootKey = sample.rootKey;
      native->samples.push_back(std::move(decoded));
    }
    score = std::move(imported.value.score);
  }
  const akseq::play::HubSchedule plan = akseq::play::scheduleFromHub(score);
  std::printf("plan: %d ticks/quarter, %d ticks, %zu track(s), %zu note(s)\n", plan.ticksPerQuarter,
              plan.lengthTicks, plan.tracks.size(),
              std::accumulate(plan.tracks.begin(), plan.tracks.end(), std::size_t{0},
                              [](std::size_t sum, const auto& track) { return sum + track.notes.size(); }));
  // THE PLAN'S SHAPE: per-track note ranges and a 1,000-tick histogram. A silent stretch in the render is visible
  // here as an empty bucket, and a track whose notes stop early is visible as a short range.
  for (const auto& track : plan.tracks) {
    if (track.notes.empty()) {
      std::printf("track %d: no notes\n", track.id);
      continue;
    }
    std::uint32_t first = track.notes.front().startTick;
    std::uint32_t last = 0;
    for (const auto& note : track.notes) {
      first = std::min<std::uint32_t>(first, note.startTick);
      last = std::max<std::uint32_t>(last, note.startTick + note.durationTicks);
    }
    std::printf("track %d: %zu note(s), ticks %u..%u\n", track.id, track.notes.size(), first, last);
  }
  {
    const std::int32_t buckets = plan.lengthTicks / 1000 + 1;
    std::vector<std::size_t> histogram(static_cast<std::size_t>(std::max(1, buckets)), 0);
    for (const auto& track : plan.tracks) {
      for (const auto& note : track.notes) {
        const std::size_t bucket = static_cast<std::size_t>(note.startTick / 1000);
        if (bucket < histogram.size()) ++histogram[bucket];
      }
    }
    std::printf("note histogram (1,000-tick buckets):");
    for (std::size_t i = 0; i < histogram.size(); ++i) {
      if (i % 10 == 0) std::printf("\n  %5zu:", i * 1000);
      std::printf(" %zu", histogram[i]);
    }
    std::printf("\n");
  }
  akseq::play::GcDspEngineConfig config;
  config.sampleRate = rate;
  config.maxVoices = 320;
  config.material = native;
  config.auxReverb = !dry;
  if (master >= 0.0) config.masterVolume = master;
  if (auxSend >= 0.0) config.auxSend = auxSend;
  config.auxEffect = room ? akseq::play::GcDspEngineConfig::AuxEffect::Room
                          : akseq::play::GcDspEngineConfig::AuxEffect::Delay;
  akseq::play::GcDspRenderer renderer(config);
  std::string error;
  if (!renderer.configureFromPlan(plan, &error)) {
    std::fprintf(stderr, "engine: %s\n", error.c_str());
    return 3;
  }
  const std::size_t frames = static_cast<std::size_t>(seconds * static_cast<double>(rate));
  std::vector<float> left(frames, 0.0F);
  std::vector<float> right(frames, 0.0F);
  for (std::size_t at = 0; at < frames; at += 1024) {
    const std::size_t count = std::min<std::size_t>(1024, frames - at);
    renderer.render(left.data() + at, right.data() + at, count);
  }
  const akseq::play::RendererStatus status = renderer.status();
  double peak = 0.0;
  double energy = 0.0;
  for (std::size_t i = 0; i < frames; ++i) {
    peak = std::max(peak, static_cast<double>(std::max(std::abs(left[i]), std::abs(right[i]))));
    energy += static_cast<double>(left[i]) * left[i];
  }
  std::printf("engine: %zu note(s) started, %zu stolen, peak %.3f, rms %.4f\n", status.notesStarted,
              status.notesStolen, peak, std::sqrt(energy / static_cast<double>(std::max<std::size_t>(1, frames))));
  if (!writeWav(outPath, left, right, rate)) {
    std::fprintf(stderr, "out: cannot write %s\n", outPath.c_str());
    return 3;
  }
  std::printf("wrote %s (%.2f s, %u Hz stereo)\n", outPath.c_str(), seconds, rate);
  return 0;
}
