// snes_lfo_sweeps — one-note LFO fixtures for the SNES output drivers, with exact operand control.
//
// WHAT THIS IS FOR. The FF6 vibrato's absolute laws (the LFO step-rate constant, the tick/tempo law,
// the depth scale and the waveform) are still inferred rather than measured against the cartridge.
// The output drivers now write a song back into a REAL .spc snapshot of the same game while leaving
// the driver untouched, so a one-note song with one vibrato setting is a playable experiment: run the
// snapshot on the cartridge's own driver in an emulator, trace the S-DSP PITCH register, and the
// laws fall out. This tool builds those fixtures.
//
// HOW EXACT OPERANDS ARE REACHED. The exporter converts the canonical (FF7-shaped) model into the
// target driver's commands, and for the LFO it inverts OUR converter's law — which is the law under
// suspicion, so letting it choose the operands would measure our own assumption. Instead each fixture
// is exported once, the emitted `$C9` is located in the snapshot's own track region, and its three
// operand bytes are PATCHED to the requested FF6 values (delay, depth, rate). The driver code, the
// sample bank and everything outside the song's region are untouched; the patch only rewrites the
// song bytes the exporter itself just wrote, then the snapshot is probed again and the bytes are
// asserted, so a fixture cannot silently carry a different setting than its name.
//
// Usage:
//   snes_lfo_sweeps --base FF6SNES/316\ The\ Prelude.spc --out scratch/lfo/ff6-sweeps
//   snes_lfo_sweeps --base <spc> --out <dir> --driver ff6 --list
//
// Exit codes: 0 ok | 2 bad arguments or a fixture that failed its own verification | 3 base missing.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_spc.h"

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::codec::snes::SpcSnapshot;

namespace {

// The FF7 note byte is (pitch class * 11 + duration index); the encoder reads key/deltaTime, not this,
// but a model that claims Category::Note with a nonsense opcode is a lie in the debugger.
constexpr int kNoteOpcode = 0;  // pitch class 0, duration index 0
constexpr int kFf6TempoOperand = 70;  // the Ending Theme's own tempo: a real, slow FF6 song

std::vector<std::uint8_t> readFile(const std::string& path, bool* ok) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (ok) *ok = false;
    return {};
  }
  if (ok) *ok = true;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

void writeFile(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
}

Event control(std::uint8_t opcode, std::uint8_t a = 0, std::uint8_t b = 0, std::uint8_t c = 0,
              std::int32_t tick = 0) {
  Event e;
  e.opcode = opcode;
  e.category = Category::Control;
  e.tick = tick;
  e.operandBytes = c != 0 ? 3u : (b != 0 ? 2u : 1u);
  e.raw = {a, b, c};
  if (opcode == 0xA0) {
    e.category = Category::End;
    e.operandBytes = 0;
    e.raw = {};
  } else if (opcode == 0xE8) {
    e.category = Category::Tempo;
    e.operandBytes = 2;
  }
  return e;
}

Event note(std::int32_t tick, int key, int deltaTicks) {
  Event e;
  e.opcode = static_cast<std::uint8_t>(kNoteOpcode);
  e.category = Category::Note;
  e.tick = tick;
  e.key = key;
  e.deltaTime = deltaTicks;
  e.duration = std::max(1, deltaTicks - 2);  // FF7's sounding span; the encoder uses deltaTime
  e.operandBytes = 0;
  return e;
}

Event rest(std::int32_t tick, int deltaTicks) {
  Event e;
  e.opcode = static_cast<std::uint8_t>(0x8F);
  e.category = Category::Rest;
  e.tick = tick;
  e.deltaTime = deltaTicks;
  e.operandBytes = 0;
  return e;
}

// One track: tempo, program, volume, the LFO, one long note, a rest, a second note (so a trace can
// measure the tick rate from key-on spacing), end.
//
// `tempoOperand` and `key` are the OPERAND-SWEEP additions (2026-10-19): the ff6_o2_*/o3_* families
// need a known tempo and a known note pitch, so the same model builder is parameterised rather than
// copied. The defaults are the shipped fixture's values, so every earlier fixture stays byte-identical.
Sequence oneNoteModel(int programSlot, int delay, int modelRateCode, int modelDepth,
                      int tempoOperand = kFf6TempoOperand, int key = 60) {
  Sequence seq;
  seq.ppqn = 48;
  seq.id = 35;
  Track track;

  // The model tempo whose FF6 operand is `tempoOperand`, through the converter's own law:
  // ff6Bpm = 60000000 / (48 * 125 * 0x27) * (operand / 256); period = bpm / kBpmPerPeriod.
  const double bpm = 60000000.0 / (48.0 * 125.0 * 0x27) *
                     (static_cast<double>(tempoOperand) / 256.0);
  const int period = static_cast<int>(std::lround(bpm / 0.0046511627906976744));
  track.events.push_back(control(0xE8, static_cast<std::uint8_t>(period & 0xFF),
                                 static_cast<std::uint8_t>((period >> 8) & 0xFF), 0, 0));
  track.events.push_back(control(0xA1, static_cast<std::uint8_t>(programSlot), 0, 0, 0));
  track.events.push_back(control(0xA3, 0x78, 0, 0, 0));
  track.events.push_back(control(0xB4, static_cast<std::uint8_t>(delay),
                                 static_cast<std::uint8_t>(modelRateCode), 0, 0));
  track.events.push_back(control(0xB5, static_cast<std::uint8_t>(modelDepth), 0, 0, 0));
  // The base is a slow song: 192 ticks is one FF7 whole-note length and FF6's ladder carries it, so
  // the encoder emits one note byte rather than a split.
  track.events.push_back(note(0, key, 192));
  track.events.push_back(rest(192, 192));
  track.events.push_back(note(384, key, 192));
  track.events.push_back(control(0xA0, 0, 0, 0, 576));
  track.endTick = 576;
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));
  return seq;
}

// One 768-tick pitched note (192 + three ties) with nothing else: the lowest-ambiguity frequency
// measurement, used for the precise rate-law points.
Sequence oneLongNoteModel(int programSlot, int key, int tempoOperand = kFf6TempoOperand) {
  Sequence seq = oneNoteModel(programSlot, 0, 1, 20, tempoOperand, key);
  auto& events = seq.tracks.front().events;
  events.erase(std::remove_if(events.begin(), events.end(),
                              [](const Event& e) {
                                return e.category == Category::Note || e.category == Category::Rest ||
                                       e.category == Category::End;
                              }),
               events.end());
  events.push_back(note(0, key, 192));
  for (int i = 1; i <= 3; ++i) {
    Event tie;
    tie.opcode = 0xA8;  // tie, duration index 0 = 192 ticks
    tie.category = Category::Tie;
    tie.tick = 192 * i;
    tie.deltaTime = 192;
    tie.operandBytes = 0;
    events.push_back(tie);
  }
  events.push_back(control(0xA0, 0, 0, 0, 768));
  seq.tracks.front().endTick = 768;
  return seq;
}


// THE DRIVER'S LIVE TRACK CURSORS, measured in the FF6 snapshots: eight consecutive words at direct-page
// `$02..$10`, each one a track start plus how far the song has already advanced. Measured on
// `FF6SNES/ff6-316.spc`: 0x1C3D / 0x1DF4 / ... against header-derived starts 0x1C24 / 0x1DE7 / ... -
// every one a small positive delta from its own track's start. The exporter leaves them alone (it copies
// the snapshot wholesale), so an exported file resumes the BASE's song position; for a one-note fixture
// that would play the middle of the base's phrase instead of the note. Rewinding them is therefore part
// of building the fixture, not of the driver.
constexpr std::uint16_t kFf6CursorTable = 0x0002;

// Point every track at the NEW song: track t's cursor becomes its header pointer's offset from the
// header's D, added to the ARAM track region. A NULL pointer (== E) becomes the region's end, where the
// fill below puts an End byte, so unused tracks stop immediately instead of reading stale base bytes.
void rewindCursors(SpcSnapshot& snapshot, const akseq::codec::snes::Ff6AramProbe& probe) {
  const std::uint16_t D = snapshot.readAram(probe.headerAram) |
                          (snapshot.readAram(static_cast<std::uint16_t>(probe.headerAram + 1)) << 8);
  const std::uint16_t E = snapshot.readAram(static_cast<std::uint16_t>(probe.headerAram + 2)) |
                          (snapshot.readAram(static_cast<std::uint16_t>(probe.headerAram + 3)) << 8);
  const std::uint16_t end = static_cast<std::uint16_t>(probe.trackRegionAram + (E - D));
  for (int t = 0; t < 8; ++t) {
    const std::uint16_t pointer =
        snapshot.readAram(static_cast<std::uint16_t>(probe.headerAram + 4 + 2 * t)) |
        (snapshot.readAram(static_cast<std::uint16_t>(probe.headerAram + 5 + 2 * t)) << 8);
    const std::uint16_t cursor =
        static_cast<std::uint16_t>(probe.trackRegionAram + (pointer - D));
    snapshot.writeAramWord(static_cast<std::uint16_t>(kFf6CursorTable + 2 * t),
                           pointer == E ? end : cursor);
  }
}

// Fill from the new song's end to the safe capacity with FF6's End byte ($EB), so a track that points
// past the stream stops rather than reading the base song's leftover bytes. Only the song's own region
// is touched (`ff6SpcSongRegionCapacity` bounds it).
void fillPastSong(SpcSnapshot& snapshot, const akseq::codec::snes::Ff6AramProbe& probe) {
  const std::uint16_t capacity = akseq::codec::snes::ff6SpcSongRegionCapacity(snapshot, probe);
  const std::uint16_t span = static_cast<std::uint16_t>(probe.endAddr - probe.trackRegionAddr);
  if (capacity == 0 || span >= capacity) return;
  for (std::uint16_t at = span; at < capacity; ++at) {
    snapshot.writeAram(static_cast<std::uint16_t>(probe.trackRegionAram + at), 0xEB);
  }
}

// Read the eight cursors back and compare with the new song's starts (unused tracks at its End). The
// writer must not report success on a fixture whose driver would resume the base song's position.
bool cursorsRewound(SpcSnapshot& snapshot, const akseq::codec::snes::Ff6AramProbe& probe) {
  const std::uint16_t D = snapshot.readAram(probe.headerAram) |
                          (snapshot.readAram(static_cast<std::uint16_t>(probe.headerAram + 1)) << 8);
  const std::uint16_t E = snapshot.readAram(static_cast<std::uint16_t>(probe.headerAram + 2)) |
                          (snapshot.readAram(static_cast<std::uint16_t>(probe.headerAram + 3)) << 8);
  const std::uint16_t end = static_cast<std::uint16_t>(probe.trackRegionAram + (E - D));
  for (int t = 0; t < 8; ++t) {
    const std::uint16_t pointer =
        snapshot.readAram(static_cast<std::uint16_t>(probe.headerAram + 4 + 2 * t)) |
        (snapshot.readAram(static_cast<std::uint16_t>(probe.headerAram + 5 + 2 * t)) << 8);
    const std::uint16_t want =
        pointer == E ? end : static_cast<std::uint16_t>(probe.trackRegionAram + (pointer - D));
    const std::uint16_t got =
        snapshot.readAram(static_cast<std::uint16_t>(kFf6CursorTable + 2 * t)) |
        (snapshot.readAram(static_cast<std::uint16_t>(kFf6CursorTable + 2 * t + 1)) << 8);
    if (want != got) {
      std::printf("    cursor %d: want %04X got %04X (D=%04X E=%04X track=%04X)\n", t, want, got, D,
                  E, probe.trackRegionAram);
      return false;
    }
  }
  return true;
}

// The one `$C9` the encoder wrote, found inside the song's own region. Returns 0 when not found or
// when the region holds more than one (a one-track one-vibrato song must hold exactly one).
std::uint32_t findVibrato(akseq::codec::snes::SpcSnapshot& snapshot,
                          const akseq::codec::snes::Ff6AramProbe& probe, int* hitsOut) {
  const std::uint16_t capacity = akseq::codec::snes::ff6SpcSongRegionCapacity(snapshot, probe);
  if (capacity == 0) {
    if (hitsOut) *hitsOut = 0;
    return 0;
  }
  const std::uint32_t begin = probe.trackRegionAram;
  const std::uint32_t end = begin + std::min<std::uint32_t>(capacity, 0x10000u - begin);
  std::vector<std::uint32_t> hits;
  for (std::uint32_t at = begin; at + 3 < end; ++at) {
    if (snapshot.readAram(static_cast<std::uint16_t>(at)) == 0xC9) hits.push_back(at);
  }
  if (hitsOut) *hitsOut = static_cast<int>(hits.size());
  return hits.size() == 1 ? hits.front() : 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::string basePath;
  std::string outDir = "scratch/lfo/ff6-sweeps";
  std::string driver = "ff6";
  bool listOnly = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--base" && i + 1 < argc) {
      basePath = argv[++i];
    } else if (arg == "--out" && i + 1 < argc) {
      outDir = argv[++i];
    } else if (arg == "--driver" && i + 1 < argc) {
      driver = argv[++i];
    } else if (arg == "--list") {
      listOnly = true;
    } else {
      std::printf("usage: snes_lfo_sweeps --base <spc> [--out <dir>] [--driver ff6] [--list]\n");
      return 2;
    }
  }
  if (basePath.empty()) {
    std::printf("snes_lfo_sweeps: --base <a real snapshot of the same game> is required\n");
    return 2;
  }
  bool readOk = false;
  const std::vector<std::uint8_t> baseBytes = readFile(basePath, &readOk);
  if (!readOk) {
    std::printf("snes_lfo_sweeps: cannot read %s\n", basePath.c_str());
    return 3;
  }
  auto base = SpcSnapshot::fromBytes(baseBytes);
  if (!base.ok()) {
    std::printf("snes_lfo_sweeps: %s\n", base.error.detail.c_str());
    return 2;
  }

  // A program slot the base song itself loaded: the exporter keeps the base's sample bank, so a slot
  // the base never used may be empty in the directory and the fixture would be silent.
  int programSlot = 0;
  if (auto decoded = akseq::codec::snes::decodeFf6SpcToFf7(base.value); decoded.ok()) {
    for (const auto& track : decoded.value.tracks) {
      bool found = false;
      for (const auto& e : track.events) {
        if (e.opcode == 0xA1) {
          programSlot = e.raw[0];
          found = true;
          break;
        }
      }
      if (found) break;
    }
  }

  const std::vector<int> delays = {0, 24, 48, 96};
  const std::vector<int> rates = {8, 16, 23, 32, 47};
  const std::vector<int> depths = {8, 18, 32, 64};
  if (listOnly) {
    std::printf("%zu fixtures: %zu delays x %zu rates x %zu depths, program slot %d\n",
                delays.size() * rates.size() * depths.size(), delays.size(), rates.size(),
                depths.size(), programSlot);
    return 0;
  }

  std::error_code ec;
  fs::create_directories(outDir, ec);
  std::ofstream manifest(fs::path(outDir) / (driver + "_lfo_sweeps.json"));
  manifest << "[\n";
  int written = 0;
  int failures = 0;
  bool firstRow = true;

  for (const int delay : delays) {
    for (const int rate : rates) {
      for (const int depth : depths) {
        // Model settings are placeholders: the patch below writes the requested FF6 operands, and the
        // model rate/depth only need to be legal so the encoder emits one 0xB4/0xB5 pair first.
        const Sequence model = oneNoteModel(programSlot, delay, 1, 20);
        auto exported = akseq::codec::snes::exportSnesSpc(driver, model, baseBytes, {});
        if (!exported.ok()) {
          std::printf("FAIL export d=%d r=%d x=%d: %s\n", delay, rate, depth,
                      exported.error.detail.c_str());
          ++failures;
          continue;
        }
        auto patched = SpcSnapshot::fromBytes(exported.value.spc);
        if (!patched.ok()) {
          std::printf("FAIL reparse: %s\n", patched.error.detail.c_str());
          ++failures;
          continue;
        }
        const auto probe = akseq::codec::snes::probeFf6SpcAram(patched.value.aram());
        int hits = 0;
        const std::uint32_t at = findVibrato(patched.value, probe, &hits);
        if (at == 0) {
          std::printf("FAIL locate $C9 (hits=%d, isFf6=%d: %s)\n", hits, probe.isFf6 ? 1 : 0,
                      probe.reason.c_str());
          ++failures;
          continue;
        }
        // PATCH 1: rewind the eight live track cursors onto THIS song and terminate the unused tracks.
        fillPastSong(patched.value, probe);
        rewindCursors(patched.value, probe);
        // PATCH 2: the exporter's own song bytes, nothing else. FF6's $C9 is (delay, depth, rate).
        patched.value.writeAram(static_cast<std::uint16_t>(at + 1), static_cast<std::uint8_t>(delay));
        patched.value.writeAram(static_cast<std::uint16_t>(at + 2), static_cast<std::uint8_t>(depth));
        patched.value.writeAram(static_cast<std::uint16_t>(at + 3), static_cast<std::uint8_t>(rate));

        // VERIFY the patch is what the filename will claim, by reading the bytes back from the file we
        // are about to write (not from the in-memory copy alone).
        const std::vector<std::uint8_t> bytes = patched.value.toBytes();
        auto verify = SpcSnapshot::fromBytes(bytes);
        bool ok = verify.ok();
        int readDelay = -1, readDepth = -1, readRate = -1;
        if (ok) {
          readDelay = verify.value.readAram(static_cast<std::uint16_t>(at + 1));
          readDepth = verify.value.readAram(static_cast<std::uint16_t>(at + 2));
          readRate = verify.value.readAram(static_cast<std::uint16_t>(at + 3));
          ok = readDelay == delay && readDepth == depth && readRate == rate;
          ok = ok && cursorsRewound(verify.value, probe);
        }
        if (!ok) {
          std::printf("FAIL verify d=%d r=%d x=%d: read back %d/%d/%d\n", delay, rate, depth,
                      readDelay, readDepth, readRate);
          ++failures;
          continue;
        }
        const std::string name = "ff6_d" + std::to_string(delay) + "_r" + std::to_string(rate) +
                                 "_x" + std::to_string(depth) + ".spc";
        writeFile(fs::path(outDir) / name, bytes);
        manifest << (firstRow ? "" : ",\n") << "  {\"file\": \"" << name << "\", \"delay\": "
                 << delay << ", \"depth\": " << depth << ", \"rate\": " << rate
                 << ", \"c9_aram\": " << at << ", \"program\": " << programSlot << "}";
        firstRow = false;
        ++written;
      }
    }
  }
  manifest << "\n]\n";

  // TWO EXTRA CONTROLS, because they answer questions the grid cannot:
  //  * no vibrato at all: the trace's baseline (the pitch series must be flat between key-ons);
  //  * six 12-tick notes under a 96-tick delay: if the delay restarts per note, NO note wobbles; if the
  //    LFO free-runs from the arm event, the later notes do. That is the per-note-vs-free-run question
  //    docs/82 section 1.4 answers for FF7 by measurement and docs/50 leaves open for FF6.
  auto exportSpecial = [&](const Sequence& model, const std::string& name, int patchDelay,
                           int patchDepth, int patchRate, const char* kind) {    auto exported = akseq::codec::snes::exportSnesSpc(driver, model, baseBytes, {});
    if (!exported.ok()) {
      std::printf("FAIL %s: %s\n", name.c_str(), exported.error.detail.c_str());
      ++failures;
      return;
    }
    auto patched = SpcSnapshot::fromBytes(exported.value.spc);
    if (!patched.ok()) {
      ++failures;
      return;
    }
    const auto probe = akseq::codec::snes::probeFf6SpcAram(patched.value.aram());
    fillPastSong(patched.value, probe);
    rewindCursors(patched.value, probe);
    if (patchDelay >= 0) {
      int hits = 0;
      const std::uint32_t at = findVibrato(patched.value, probe, &hits);
      if (at == 0) {
        std::printf("FAIL %s: $C9 not found (hits %d)\n", name.c_str(), hits);
        ++failures;
        return;
      }
      patched.value.writeAram(static_cast<std::uint16_t>(at + 1), static_cast<std::uint8_t>(patchDelay));
      patched.value.writeAram(static_cast<std::uint16_t>(at + 2), static_cast<std::uint8_t>(patchDepth));
      patched.value.writeAram(static_cast<std::uint16_t>(at + 3), static_cast<std::uint8_t>(patchRate));
    }
    writeFile(fs::path(outDir) / name, patched.value.toBytes());
    std::printf("wrote %s (%s)\n", name.c_str(), kind);
    ++written;
  };

  {
    // No vibrato: the same one-note song with the 0xB4/0xB5 pair removed.
    Sequence model = oneNoteModel(programSlot, 0, 1, 20);
    auto& events = model.tracks.front().events;
    events.erase(std::remove_if(events.begin(), events.end(),
                                [](const Event& e) { return e.opcode == 0xB4 || e.opcode == 0xB5; }),
                 events.end());
    exportSpecial(model, "ff6_control_novib.spc", -1, -1, -1, "no vibrato: the trace's baseline");
  }
  {
    // Six 12-tick notes, 12-tick rests, under a 96-tick delay.
    Sequence model = oneNoteModel(programSlot, 96, 1, 20);
    auto& events = model.tracks.front().events;
    // The End must go too: appending notes after an 0xA0 would leave them unreachable, and the encoder
    // stops at the first End (measured the hard way here: the first build emitted an 11-byte song with
    // no notes at all).
    events.erase(std::remove_if(events.begin(), events.end(),
                                [](const Event& e) {
                                  return e.category == Category::Note || e.category == Category::Rest ||
                                         e.category == Category::End;
                                }),
                 events.end());
    std::int32_t tick = 0;
    for (int i = 0; i < 6; ++i) {
      events.push_back(note(tick, 60, 12));
      tick += 12;
      events.push_back(rest(tick, 12));
      tick += 12;
    }
    events.push_back(control(0xA0, 0, 0, 0, tick));
    model.tracks.front().endTick = tick;
    exportSpecial(model, "ff6_shortnotes_d96.spc", 96, 18, 47,
                  "six 12-tick notes, 96-tick delay: per-note restart vs free-run");
  }

  // TWO LONG SINGLE NOTES, 768 ticks each (192 + three ties). A rest-free sustained note is what makes
  // the LFO measurable without a wall-clock assumption: the note's length in TICKS is known by
  // construction, so cycles per tick = cycles / 768 regardless of how fast the emulator runs. Two
  // rates (23 and 8) also test that the increment law is linear between them.
  for (const int rate : {23, 8}) {
    Sequence model = oneNoteModel(programSlot, 0, 1, 20);
    auto& events = model.tracks.front().events;
    events.erase(std::remove_if(events.begin(), events.end(),
                                [](const Event& e) {
                                  return e.category == Category::Note || e.category == Category::Rest ||
                                         e.category == Category::End;
                                }),
                 events.end());
    events.push_back(note(0, 60, 192));
    for (int i = 1; i <= 3; ++i) {
      Event tie;
      tie.opcode = 0xA8;  // tie, duration index 0 = 192 ticks
      tie.category = Category::Tie;
      tie.tick = 192 * i;
      tie.deltaTime = 192;
      tie.operandBytes = 0;
      events.push_back(tie);
    }
    events.push_back(control(0xA0, 0, 0, 0, 768));
    model.tracks.front().endTick = 768;
    exportSpecial(model, "ff6_longnote_r" + std::to_string(rate) + "_x18.spc", 0, 18, rate,
                  "768-tick single note: cycles per tick, no wall-clock assumption");
  }

  // THE CLEANEST CASE: ONE 192-tick note and nothing else (then End). No rest, no tie, so the pitch
  // segment is the note and only the note; cycles per tick = cycles / 192 with no ambiguity about
  // where the note starts or stops. The no-vibrato twin is its control.
  {
    Sequence model = oneNoteModel(programSlot, 0, 1, 20);
    auto& events = model.tracks.front().events;
    events.erase(std::remove_if(events.begin(), events.end(),
                                [](const Event& e) {
                                  return e.category == Category::Note || e.category == Category::Rest ||
                                         e.category == Category::End;
                                }),
                 events.end());
    events.push_back(note(0, 60, 192));
    events.push_back(control(0xA0, 0, 0, 0, 192));
    model.tracks.front().endTick = 192;
    exportSpecial(model, "ff6_singlenote_r23_x18.spc", 0, 18, 23,
                  "one 192-tick note: cycles per tick with no ambiguity");
  }
  {
    Sequence model = oneNoteModel(programSlot, 0, 1, 20);
    auto& events = model.tracks.front().events;
    events.erase(std::remove_if(events.begin(), events.end(),
                                [](const Event& e) {
                                  return e.category == Category::Note || e.category == Category::Rest ||
                                         e.category == Category::End;
                                }),
                 events.end());
    events.push_back(note(0, 60, 192));
    events.push_back(control(0xA0, 0, 0, 0, 192));
    model.tracks.front().endTick = 192;
    exportSpecial(model, "ff6_singlenote_novib.spc", -1, -1, -1, "one note, no vibrato: control");
  }

  // ============================================================================
  // THE OPERAND SWEEP (2026-10-19, frame-time measurement). The grid above patches its `$C9` bytes as
  // (delay, DEPTH, RATE) and names them that way, but the DRIVER reads them as (delay, OP2, OP3) and an
  // emulated-time capture showed the two operands DECOUPLE:
  //
  //     frequency  f = K / op2          (op2 = the byte at $C9+2, "raw[1]")
  //     excursion  p-p = 0.708 x (op3+1) S-DSP PITCH register units, unipolar UP from the note's
  //                                      own pitch, independent of op2 (op3 = the byte at $C9+3)
  //
  // measured at tempo 70 (K ~= 102.6 Hz, tempo dependence being measured by the t46/t140 variants
  // below). So the fixtures here are named by the BYTES they carry (o2/o3), not by a role: a sweep
  // whose frequency changes is an o2 sweep, and one whose amplitude changes is an o3 sweep. The
  // driver's own state cells confirm the shape: `$F6C1` is a countdown reloaded from op2 that
  // decrements at a constant ~205.3 events/s, and each wrap flips the triangle, so f = 205.3/(2*op2).
  //
  // EVERY fixture below is verified like the grid: the `$C9` operands are read back from the written
  // file, the track cursors are asserted on the new song, and the tempo operand is asserted, so a
  // fixture whose name and bytes disagree is a failure (exit 2), never a silent pass.
  // ============================================================================
  // The song stream starts at the track region with the tick-0 Tempo event, because the model's first
  // event is the tempo. So the tempo operand is `$F0` at the region start followed by the operand --
  // scanning for $F0 anywhere would ALSO match the Volume command's operand byte, which happens to be
  // $F0 in these fixtures (measured: two $F0 bytes in the stream, only the first is a command).
  auto findTempoOperand = [&](const SpcSnapshot& snapshot,
                              const akseq::codec::snes::Ff6AramProbe& probe, int* countOut) -> int {
    const std::uint32_t begin = probe.trackRegionAram;
    if (begin + 1 >= 0x10000) {
      if (countOut) *countOut = 0;
      return -1;
    }
    if (snapshot.readAram(static_cast<std::uint16_t>(begin)) != 0xF0) {
      if (countOut) *countOut = 0;
      return -1;
    }
    if (countOut) *countOut = 1;
    return snapshot.readAram(static_cast<std::uint16_t>(begin + 1));
  };

  auto exportOperand = [&](const Sequence& model, const std::string& name, int delay, int op2,
                           int op3, int tempoOperand) -> bool {
    auto exported = akseq::codec::snes::exportSnesSpc(driver, model, baseBytes, {});
    if (!exported.ok()) {
      std::printf("FAIL %s: %s\n", name.c_str(), exported.error.detail.c_str());
      ++failures;
      return false;
    }
    auto patched = SpcSnapshot::fromBytes(exported.value.spc);
    if (!patched.ok()) {
      std::printf("FAIL %s: reparse: %s\n", name.c_str(), patched.error.detail.c_str());
      ++failures;
      return false;
    }
    const auto probe = akseq::codec::snes::probeFf6SpcAram(patched.value.aram());
    if (!probe.isFf6) {
      std::printf("FAIL %s: probe: %s\n", name.c_str(), probe.reason.c_str());
      ++failures;
      return false;
    }
    fillPastSong(patched.value, probe);
    rewindCursors(patched.value, probe);
    int hits = 0;
    const std::uint32_t at = findVibrato(patched.value, probe, &hits);
    if (at == 0) {
      std::printf("FAIL %s: $C9 not found (hits %d)\n", name.c_str(), hits);
      ++failures;
      return false;
    }
    patched.value.writeAram(static_cast<std::uint16_t>(at + 1), static_cast<std::uint8_t>(delay));
    patched.value.writeAram(static_cast<std::uint16_t>(at + 2), static_cast<std::uint8_t>(op2));
    patched.value.writeAram(static_cast<std::uint16_t>(at + 3), static_cast<std::uint8_t>(op3));
    // VERIFY from the bytes that will be written, not from memory alone.
    const std::vector<std::uint8_t> bytes = patched.value.toBytes();
    auto verify = SpcSnapshot::fromBytes(bytes);
    bool ok = verify.ok();
    if (ok) {
      auto vp = akseq::codec::snes::probeFf6SpcAram(verify.value.aram());
      int vhits = 0;
      const std::uint32_t vat = findVibrato(verify.value, vp, &vhits);
      int tcount = 0;
      const int tempo = findTempoOperand(verify.value, vp, &tcount);
      ok = vat == at && verify.value.readAram(static_cast<std::uint16_t>(vat + 1)) == delay &&
           verify.value.readAram(static_cast<std::uint16_t>(vat + 2)) == op2 &&
           verify.value.readAram(static_cast<std::uint16_t>(vat + 3)) == op3 &&
           cursorsRewound(verify.value, vp) && tcount == 1 && tempo == tempoOperand;
      if (!ok) {
        std::printf("FAIL %s: read back %d/%d/%d tempo %d (count %d) at %#x\n", name.c_str(),
                    verify.value.readAram(static_cast<std::uint16_t>(vat + 1)),
                    verify.value.readAram(static_cast<std::uint16_t>(vat + 2)),
                    verify.value.readAram(static_cast<std::uint16_t>(vat + 3)), tempo, tcount, vat);
      }
    }
    if (!ok) {
      ++failures;
      return false;
    }
    writeFile(fs::path(outDir) / name, bytes);
    std::printf("wrote %s (o2=%d o3=%d tempo=%d)\n", name.c_str(), op2, op3, tempoOperand);
    ++written;
    return true;
  };

  // 1. THE FREQUENCY KNOB (o2): amplitude stays at the o3=18 point while the period sweeps 8:1.
  for (const int op2 : {4, 8, 12, 18, 24, 32, 48}) {
    exportOperand(oneNoteModel(programSlot, 0, 1, 20), "ff6_o2_" + std::to_string(op2) + "_o3_18.spc",
                  0, op2, 18, kFf6TempoOperand);
  }
  // 2. THE AMPLITUDE KNOB (o3): frequency stays at the o2=18 point while the excursion sweeps. o3=0
  //    and o3=1 are the zero/smallest cases; o3=63 is the 6-bit ceiling; 127 measures whether the
  //    driver masks o3 (if it does, 127 must read the same p-p as 63).
  for (const int op3 : {0, 1, 2, 4, 8, 16, 23, 32, 47, 63, 127}) {
    exportOperand(oneNoteModel(programSlot, 0, 1, 20), "ff6_o2_18_o3_" + std::to_string(op3) + ".spc",
                  0, 18, op3, kFf6TempoOperand);
  }
  // 3. THE TEMPO DEPENDENCE OF K: identical op2/op3 at tempo operands 46 and 140 (70 is the grid).
  //    If f moves with the tick rate the converter must carry tempo into the rate law; if it stays
  //    ~5.7 Hz the LFO clock is tempo-independent.
  for (const int tempo : {46, 140}) {
    exportOperand(oneNoteModel(programSlot, 0, 1, 20, tempo),
                  "ff6_o2_18_o3_18_t" + std::to_string(tempo) + ".spc", 0, 18, 18, tempo);
  }
  // 4. THE PITCH DEPENDENCE OF THE EXCURSION: the same op2/op3 at three note keys. Register units
  //    staying constant means absolute-register (cents shrink as the note rises); cents staying
  //    constant means pitch-relative like FF7.
  for (const int key : {48, 84}) {
    exportOperand(oneNoteModel(programSlot, 0, 1, 20, kFf6TempoOperand, key),
                  "ff6_o2_18_o3_18_k" + std::to_string(key) + ".spc", 0, 18, 18,
                  kFf6TempoOperand);
  }
  exportOperand(oneNoteModel(programSlot, 0, 1, 20, kFf6TempoOperand, 84),
                "ff6_o2_18_o3_63_k84.spc", 0, 18, 63, kFf6TempoOperand);
  // 5. LONG NOTES for the precise frequency points on both sides of the o2 range, and one high-key
  //    long note so the pitch-relativity answer has cycles to spare.
  exportOperand(oneLongNoteModel(programSlot, 60),
                "ff6_long_o2_18_o3_18_k60.spc", 0, 18, 18, kFf6TempoOperand);
  exportOperand(oneLongNoteModel(programSlot, 60),
                "ff6_long_o2_4_o3_18_k60.spc", 0, 4, 18, kFf6TempoOperand);
  exportOperand(oneLongNoteModel(programSlot, 60),
                "ff6_long_o2_48_o3_18_k60.spc", 0, 48, 18, kFf6TempoOperand);
  exportOperand(oneLongNoteModel(programSlot, 84),
                "ff6_long_o2_18_o3_18_k84.spc", 0, 18, 18, kFf6TempoOperand);

  std::printf("wrote %d fixture(s) to %s (%d failure(s))\n", written, outDir.c_str(), failures);
  std::printf("base: %s; program slot %d; FF6 tempo operand %d\n", basePath.c_str(), programSlot,
              kFf6TempoOperand);
  return failures == 0 ? 0 : 2;
}
