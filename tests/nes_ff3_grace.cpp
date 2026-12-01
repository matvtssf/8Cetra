// FF3 (NES) GRACE NOTES - THE ONE-FRAME NOTE THE AKAO TARGET COULD NOT WRITE. A gate, and the
// three-stage dump a fix round reads.
//
// The user's report (2026-11-29): "Elia, The Maiden of Water has a little trill slur at the beginning of
// some notes, however our interpretation of it seems to have it missing." The gesture is WRITTEN NOTES:
// a one-NES-tick grace note a tone above the note it slurs into (Elia: `rest 3 | rest 2 | G 1 | F 12`),
// and FF3's "Boo"/"Bahamut" trills alternate a one-tick note with a seven-tick one. One NES tick is two
// master ticks, and AKAO's delta table has no entry below three - so `emitSpan` dropped every such note
// and counted it (`ticksNotRepresentable`). Measured before the fix: 129 notes in 11 songs (FF2 60,
// FF3 69), every one absent from the target the app plays.
//
// The format does write the span: `0xA2 NextNoteLength` followed by the note byte (akao_seq.cpp reads
// the operand as that byte's delta; the real FF7 corpus carries 15,307 of them). So the contract is:
//
//   every note the HUB lands is in the TARGET, at its own tick, with its own written span, and the
//   exported BYTES decode back to the same notes (model -> layout -> encode -> decode).
//
// `tests/nes_notes.cpp` compares the codec's model with the decoded bytes and could not see this loss:
// the codec dropped the note BEFORE its model, so neither side of that comparison ever held a two-tick
// note (AGENTS.md section 5, "the check could not detect the bug"). This gate starts at the hub.
//
//   nes_ff3_grace                                the gate (fixture-free part, then the ROMs)
//   nes_ff3_grace --dump <song> <track> [from to] one FF3 track, the three stages side by side
//   nes_ff3_grace --census <song>                every short note in one FF3 song
//   nes_ff3_grace --corpus [--detail]            every short note in the three ROMs
//
// The ROMs are fixtures (AGENTS.md section 9); without them the ROM part SKIPS (exit 3).

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/nes/nes_drivers.h"
#include "akseq/codec/nes/nes_ff1.h"
#include "akseq/codec/nes/nes_ff2.h"
#include "akseq/codec/nes/nes_ff3.h"
#include "akseq/codec/nes/nes_hub.h"
#include "akseq/codec/nes/nes_rom.h"
#include "akseq/codec/nes/nes_song_names.h"
#include "akseq/codec/nes/nes_to_akao.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <span>
#include <string>
#include <vector>

#ifndef AKSEQ_NES_DIR
#define AKSEQ_NES_DIR "FF123NES"
#endif

namespace {

namespace akao = akseq::codec::akao;
namespace nes = akseq::codec::nes;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", message.c_str());
  }
}

void checkEq(long long actual, long long expected, const std::string& message) {
  ++g_checks;
  if (actual != expected) {
    ++g_failures;
    std::printf("  FAIL: %s (actual %lld, expected %lld)\n", message.c_str(), actual, expected);
  }
}

bool readFile(const std::string& path, std::vector<std::uint8_t>& out) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return !out.empty();
}

std::span<const std::uint8_t> bankImage(std::span<const std::uint8_t> rom, std::uint32_t at) {
  if (at >= rom.size()) return {};
  return rom.subspan(at, std::min<std::size_t>(rom.size() - at, 0x4000));
}

std::uint16_t readWord(std::span<const std::uint8_t> bank, std::size_t offset) {
  if (offset + 1 >= bank.size()) return 0xFFFF;
  return static_cast<std::uint16_t>(bank[offset] | (bank[offset + 1] << 8));
}

struct Stages {
  bool ok = false;
  std::string error;
  nes::NesGame game = nes::NesGame::Unknown;
  nes::Ff3Song source;
  nes::NesHubSong hub;
  nes::NesTargetSong target;
};

// FF1's and FF2's paths of `decodeNesRomSong` (nes_rom.cpp): the same decode call and the same hub
// landing, so the census below sees every game's model rather than only FF3's.
bool stagesForFf1Ff2(std::span<const std::uint8_t> rom, const nes::NesRomProbe& probe, int songNumber,
                     Stages& out) {
  const auto bank = bankImage(rom, probe.engineBankFileOffset);
  if (bank.size() < 0x4000) {
    out.error = "engine bank truncated";
    return false;
  }
  if (probe.game == nes::NesGame::Ff1) {
    const std::size_t entry = static_cast<std::size_t>(songNumber) * 8;
    const std::array<std::uint16_t, nes::kFf1ChannelCount> offsets = {
        readWord(bank, entry), readWord(bank, entry + 2), readWord(bank, entry + 4)};
    auto song = nes::decodeFf1Song(bank, offsets, static_cast<std::uint8_t>(songNumber + 1));
    if (!song.ok()) {
      out.error = song.error.detail;
      return false;
    }
    out.hub = nes::ff1ToHub(song.value);
  } else {
    auto song = nes::decodeFf2Song(bank, static_cast<std::uint8_t>(songNumber));
    if (!song.ok()) {
      out.error = song.error.detail;
      return false;
    }
    out.hub = nes::ff2ToHub(song.value);
  }
  out.game = probe.game;
  out.target = nes::nesToAkao(out.hub.sequence, {}, nes::NesTargetOptions{});
  out.ok = true;
  return true;
}

// The FF3 path of `decodeNesRomSong`, with the intermediate stages kept (nes_rom.cpp returns only the
// tallies and the target). Same table lookup, same two-half window, same decode calls.
Stages stagesFor(std::span<const std::uint8_t> rom, int songNumber) {
  Stages out;
  int remaining = songNumber;
  const nes::NesFf3TrackTable* segment = nullptr;
  for (const nes::NesFf3TrackTable& table : nes::kNesFf3TrackTables) {
    if (remaining < table.entries) {
      segment = &table;
      break;
    }
    remaining -= table.entries;
  }
  if (segment == nullptr) {
    out.error = "song number outside the five segment tables";
    return out;
  }
  const auto bank = bankImage(rom, segment->bankRomOffset);
  if (bank.size() < 0x2000) {
    out.error = "music bank truncated";
    return out;
  }
  const std::size_t tableIndex = static_cast<std::size_t>(remaining);
  const std::uint16_t headerAddress = readWord(bank, (segment->tableAddress & 0x1FFF) + tableIndex * 2);
  if (headerAddress == 0xFFFF) {
    out.error = "no header";
    return out;
  }
  std::array<std::uint16_t, nes::kFf3ChannelCount> offsets{};
  for (int channel = 0; channel < nes::kFf3ChannelCount; ++channel) {
    offsets[static_cast<std::size_t>(channel)] =
        readWord(bank, (headerAddress & 0x1FFF) + static_cast<std::size_t>(channel) * 2);
  }
  std::vector<std::uint8_t> window(0x4000);
  std::copy_n(bank.begin(), 0x2000, window.begin());
  std::copy_n(bank.begin(), 0x2000, window.begin() + 0x2000);
  auto decoded = nes::decodeFf3Song(window, offsets, static_cast<std::uint8_t>(songNumber));
  if (!decoded.ok()) {
    out.error = decoded.error.detail;
    return out;
  }
  out.game = nes::NesGame::Ff3;
  out.source = std::move(decoded.value);
  std::vector<nes::Ff3AsrEnvelope> envelopes;
  if (const auto v = nes::decodeFf3VolumeEnvelopes(bankImage(rom, 16 + 0x36 * 0x2000)); v.ok()) {
    envelopes = v.value;
  }
  std::vector<nes::Ff3PitchEnvelope> pitch;
  if (const auto v = nes::decodeFf3PitchEnvelopes(bankImage(rom, 16 + 0x36 * 0x2000)); v.ok()) {
    pitch = v.value;
  }
  out.hub = nes::ff3ToHub(out.source, envelopes.empty() ? nullptr : &envelopes,
                          pitch.empty() ? nullptr : &pitch);
  out.target = nes::nesToAkao(out.hub.sequence, {}, nes::NesTargetOptions{});
  out.ok = true;
  return out;
}

const char* kChannel[5] = {"sq1", "sq2", "tri", "noise", "kick"};

void printEvent(const akao::Event& e) {
  std::printf("      tick %6d  %-15s op %02X key %3d delta %3d dur %3d", static_cast<int>(e.tick),
              e.mnemonic != nullptr ? e.mnemonic : "?", e.opcode, e.key, static_cast<int>(e.deltaTime),
              static_cast<int>(e.duration));
  if (e.operandBytes > 0) std::printf("  raw %02X %02X", e.raw[0], e.raw[1]);
  std::printf("\n");
}

int dump(const Stages& s, int trackNumber, int fromTick, int toTick, bool everyEvent) {
  const std::size_t t = static_cast<std::size_t>(trackNumber - 1);
  const nes::Ff3Track& src = s.source.tracks[t];
  const akao::Track& hub = s.hub.sequence.tracks[t];
  const akao::Track& target = s.target.sequence.tracks[t];
  const bool notesOnly = fromTick < 0;
  // The window is in MASTER ticks (the hub's and the target's); the source walk is in NES ticks, half.
  const auto inWindow = [notesOnly, fromTick, toTick](std::int32_t tick) {
    return notesOnly || (tick >= fromTick && tick <= toTick);
  };

  std::printf("SOURCE track %zu (%s), %zu notes, loopsForever %d, loopTick %d, endTick %d\n", t + 1,
              kChannel[t], src.notes.size(), src.loopsForever ? 1 : 0, src.loopTick, src.endTick);
  for (const nes::Ff3Note& n : src.notes) {
    if (inWindow(n.tick * nes::kNesTicksToMaster)) {
      std::printf("      tick %6d  note @%04X key %3d len %3d (code %X)%s\n", n.tick, n.offset, n.key,
                  n.lengthTicks, n.lengthCode, n.lengthTicks <= 4 ? "   <-- SHORT" : "");
    }
  }
  std::printf("HUB    track %zu, %zu events, endTick %d\n", t + 1, hub.events.size(), hub.endTick);
  for (const akao::Event& e : hub.events) {
    if ((everyEvent || e.category == akao::Category::Note) && inWindow(e.tick)) printEvent(e);
  }
  std::printf("TARGET track %zu, %zu events, endTick %d\n", t + 1, target.events.size(), target.endTick);
  for (const akao::Event& e : target.events) {
    if ((everyEvent || e.category == akao::Category::Note) && inWindow(e.tick)) printEvent(e);
  }
  return 0;
}

int census(const Stages& s, int song) {
  // Every note the source wrote at <= 4 NES ticks, and what became of it at the two later stages: the
  // note (if any) whose hub/target tick is exactly twice the source tick.
  int shortNotes = 0;
  int missingInHub = 0;
  int missingInTarget = 0;
  for (std::size_t t = 0; t < s.source.tracks.size(); ++t) {
    const nes::Ff3Track& src = s.source.tracks[t];
    if (src.channel == nes::Ff3Channel::Noise || src.channel == nes::Ff3Channel::Kick) continue;
    const akao::Track& hub = s.hub.sequence.tracks[t];
    const akao::Track& target = s.target.sequence.tracks[t];
    const auto noteAt = [](const akao::Track& track, std::int32_t tick, int key) {
      for (const akao::Event& e : track.events) {
        if (e.category == akao::Category::Note && e.tick == tick && (key < 0 || e.key == key)) return true;
      }
      return false;
    };
    for (const nes::Ff3Note& n : src.notes) {
      if (n.lengthTicks > 4) continue;
      ++shortNotes;
      const std::int32_t master = n.tick * nes::kNesTicksToMaster;
      const int landedKey = src.channel == nes::Ff3Channel::Triangle ? n.key - 12 : n.key;
      const bool inHub = noteAt(hub, master, landedKey);
      const bool inTarget = noteAt(target, master, -1);
      if (!inHub) ++missingInHub;
      if (!inTarget) ++missingInTarget;
      std::printf("  %s tick %6d key %3d len %d  -> hub %s target %s\n", kChannel[t], n.tick, n.key,
                  n.lengthTicks, inHub ? "present" : "MISSING", inTarget ? "present" : "MISSING");
    }
  }
  std::printf("song %d: %d short notes; missing in hub %d, missing in target %d\n", song, shortNotes,
              missingInHub, missingInTarget);
  return 0;
}

// THE SPAN OF A MODEL EVENT, the way the codec reads it (nes_to_akao.cpp: `deltaTime`, else `duration`).
std::int32_t spanOf(const akao::Event& e) {
  return e.deltaTime != 0 ? e.deltaTime : e.duration;
}

struct CensusRow {
  int song = 0;
  std::int32_t tick = 0;
  std::string prevKind;        // "rest" / "note" / "none"
  std::int32_t prevSpan = 0;
  std::string nextKind;        // "rest" / "note" / "none"
  std::int32_t nextSpan = 0;
  bool inTarget = false;
};

// Every note in every song of the three ROMs whose span is below the AKAO delta table's smallest entry
// (3 master ticks), with its two neighbours. The histogram of (previous kind/span, next kind/span) is
// what decides how general the repair has to be; `inTarget` says whether the note survived the codec.
int corpus(const std::string& dir, bool detail) {
  struct Game {
    const char* file;
    const char* name;
  };
  const Game games[] = {
      {"Final Fantasy (USA).nes", "ff1"},
      {"Final Fantasy II (USA) (Proto).nes", "ff2"},
      {"Final Fantasy III (Japan).nes", "ff3"},
  };
  const auto table = akao::deltaTimeTable();
  const int smallest = *std::min_element(table.begin(), table.end());
  std::printf("AKAO delta table (master ticks):");
  for (const std::uint16_t t : table) std::printf(" %u", static_cast<unsigned>(t));
  std::printf("   smallest = %d\n\n", smallest);

  long long totalSongs = 0;
  long long totalNotes = 0;
  for (const Game& game : games) {
    std::vector<std::uint8_t> rom;
    if (!readFile(dir + "/" + game.file, rom)) {
      std::printf("%s: ROM not present; skipped\n", game.name);
      continue;
    }
    const nes::NesRomProbe probe = nes::probeNesRom(rom);
    if (probe.game == nes::NesGame::Unknown) {
      std::printf("%s: not recognised; skipped\n", game.name);
      continue;
    }
    std::vector<CensusRow> rows;
    long long notes = 0;
    for (int song = 0; song < probe.songCount; ++song) {
      Stages s;
      if (probe.game == nes::NesGame::Ff3) {
        s = stagesFor(rom, song);
      } else if (!stagesForFf1Ff2(rom, probe, song, s)) {
        continue;
      }
      if (!s.ok) continue;
      ++totalSongs;
      for (std::size_t t = 0; t < s.hub.sequence.tracks.size(); ++t) {
        const akao::Track& hub = s.hub.sequence.tracks[t];
        const akao::Track& target = s.target.sequence.tracks[t];
        for (std::size_t i = 0; i < hub.events.size(); ++i) {
          const akao::Event& e = hub.events[i];
          if (e.category != akao::Category::Note) continue;
          ++notes;
          const std::int32_t span = spanOf(e);
          if (span >= smallest) continue;
          CensusRow row;
          row.song = song;
          row.tick = e.tick;
          row.prevKind = "none";
          row.nextKind = "none";
          for (std::size_t j = i; j-- > 0;) {
            const akao::Event& p = hub.events[j];
            if (p.category == akao::Category::Note ||
                p.category == akao::Category::Rest ||
                p.category == akao::Category::Tie) {
              row.prevKind = p.category == akao::Category::Note ? "note" : "rest";
              row.prevSpan = spanOf(p);
              break;
            }
          }
          for (std::size_t j = i + 1; j < hub.events.size(); ++j) {
            const akao::Event& n = hub.events[j];
            if (n.category == akao::Category::Note ||
                n.category == akao::Category::Rest ||
                n.category == akao::Category::Tie) {
              row.nextKind = n.category == akao::Category::Note ? "note" : "rest";
              row.nextSpan = spanOf(n);
              break;
            }
          }
          for (const akao::Event& te : target.events) {
            if (te.category == akao::Category::Note && te.tick == e.tick) {
              row.inTarget = true;
              break;
            }
          }
          rows.push_back(row);
        }
      }
    }
    totalNotes += notes;
    // THE TALLY THE CODEC KEEPS FOR WHAT IT COULD NOT WRITE, split into the short notes this round is
    // about (2 ticks each) and EVERYTHING ELSE. A non-zero remainder is a span the greedy split missed.
    long long unrepresentable = 0;
    long long shortTicks = 0;
    std::map<int, int> songsWithRemainder;
    for (int song = 0; song < probe.songCount; ++song) {
      Stages s;
      if (probe.game == nes::NesGame::Ff3) {
        s = stagesFor(rom, song);
      } else if (!stagesForFf1Ff2(rom, probe, song, s)) {
        continue;
      }
      if (!s.ok) continue;
      unrepresentable += s.target.tally.ticksNotRepresentable;
      long long songShort = 0;
      for (const akao::Track& track : s.hub.sequence.tracks) {
        for (const akao::Event& e : track.events) {
          if (e.category == akao::Category::Note && spanOf(e) < smallest) songShort += spanOf(e);
        }
      }
      shortTicks += songShort;
      if (s.target.tally.ticksNotRepresentable > songShort) {
        songsWithRemainder[song] = s.target.tally.ticksNotRepresentable - static_cast<int>(songShort);
      }
    }
    std::printf("%s: ticksNotRepresentable %lld (short notes in the hub: %lld, %s)\n", game.name,
                unrepresentable, shortTicks,
                unrepresentable == 0 ? "every one written" : "SOME NOT WRITTEN");
    for (const auto& [song, ticks] : songsWithRemainder) {
      const char* name = nes::nesSongName(probe.game, song);
      std::printf("    song %2d: %d tick(s) lost that are not short notes  %s\n", song, ticks,
                  name != nullptr ? name : "");
    }
    long long missing = 0;
    std::map<std::string, int> shapes;
    std::map<int, int> songsWith;
    for (const CensusRow& row : rows) {
      if (!row.inTarget) ++missing;
      char shape[96];
      std::snprintf(shape, sizeof shape, "prev %s %d | next %s %d", row.prevKind.c_str(), row.prevSpan,
                    row.nextKind.c_str(), row.nextSpan);
      ++shapes[shape];
      if (!row.inTarget) ++songsWith[row.song];
    }
    std::printf("%s: %d songs, %lld notes, %zu below the table minimum, %lld of those absent from the "
                "target, in %zu song(s)\n",
                game.name, probe.songCount, notes, rows.size(), missing, songsWith.size());
    for (const auto& [shape, count] : shapes) std::printf("    %5d  %s\n", count, shape.c_str());
    for (const auto& [song, count] : songsWith) {
      const char* name = nes::nesSongName(probe.game, song);
      // THE TEMPOS THE SONG SETS, and whether DOUBLING them still fits AKAO's 16-bit tempo operand
      // (docs/126 §2.4's exact fix: one NES tick = four master ticks, tempo x2). `tempoOperandFor` is
      // `bpm / 0.0046512` (nes_to_akao.cpp), so the operand tops out at 65535 = 304.8 BPM.
      Stages s;
      std::string tempos = "?";
      bool fits = true;
      if (probe.game == nes::NesGame::Ff3) {
        s = stagesFor(rom, song);
      } else {
        stagesForFf1Ff2(rom, probe, song, s);
      }
      if (s.ok) {
        std::map<int, int> bpmCount;
        for (const akao::Track& track : s.hub.sequence.tracks) {
          for (const akao::Event& e : track.events) {
            if (e.category == akao::Category::Tempo && e.operand > 0) ++bpmCount[e.operand];
          }
        }
        tempos.clear();
        for (const auto& [bpm, n] : bpmCount) {
          if (!tempos.empty()) tempos += ",";
          tempos += std::to_string(bpm);
          if (static_cast<long>(std::lround(2.0 * bpm / 0.0046512)) > 65535) fits = false;
        }
        if (bpmCount.empty()) {
          tempos = "none(default 150)";
        }
      }
      std::printf("    song %2d: %d grace note(s) lost  %-50s tempos %-22s x2 fits the tempo operand: %s\n",
                  song, count, name != nullptr ? name : "", tempos.c_str(), fits ? "yes" : "NO");
    }
    if (detail) {
      // THE VOICE-EVENT CONTEXT of every short note: three events before, the note, three after, as
      // `key:span` (a rest is `r:span`). Runs of short notes and unwritable neighbours show up here.
      for (int song = 0; song < probe.songCount; ++song) {
        Stages s;
        if (probe.game == nes::NesGame::Ff3) {
          s = stagesFor(rom, song);
        } else if (!stagesForFf1Ff2(rom, probe, song, s)) {
          continue;
        }
        if (!s.ok) continue;
        for (std::size_t t = 0; t < s.hub.sequence.tracks.size(); ++t) {
          const akao::Track& hub = s.hub.sequence.tracks[t];
          std::vector<const akao::Event*> voice;
          for (const akao::Event& e : hub.events) {
            if (e.category == akao::Category::Note || e.category == akao::Category::Rest ||
                e.category == akao::Category::Tie) {
              voice.push_back(&e);
            }
          }
          for (std::size_t i = 0; i < voice.size(); ++i) {
            if (voice[i]->category != akao::Category::Note) continue;
            if (spanOf(*voice[i]) >= smallest) continue;
            std::printf("    song %2d track %zu:", song, t + 1);
            const std::size_t from = i > 3 ? i - 3 : 0;
            for (std::size_t j = from; j < std::min(voice.size(), i + 4); ++j) {
              const akao::Event& e = *voice[j];
              std::printf(" %s%s:%d", j == i ? "[" : "", e.category == akao::Category::Note
                                                              ? std::to_string(e.key).c_str()
                                                              : "r",
                          spanOf(e));
              if (j == i) std::printf("]");
            }
            std::printf("\n");
          }
        }
      }
    }
    std::printf("\n");
  }
  std::printf("TOTAL: %lld songs, %lld notes\n", totalSongs, totalNotes);
  return 0;
}

// =============================================================================================
// THE GATE
// =============================================================================================

struct ModelNote {
  std::int32_t tick = 0;
  int key = 0;
  std::int32_t span = 0;  // the WRITTEN span: the note plus the ties that extend it
};

std::vector<ModelNote> modelNotesOf(const akao::Track& track) {
  std::vector<ModelNote> notes;
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    const akao::Event& e = track.events[i];
    if (e.category != akao::Category::Note) continue;
    ModelNote note;
    note.tick = e.tick;
    note.key = e.key;
    note.span = spanOf(e);
    for (std::size_t j = i + 1; j < track.events.size(); ++j) {
      const akao::Event& next = track.events[j];
      if (next.category == akao::Category::Note || next.category == akao::Category::Rest) break;
      if (next.category != akao::Category::Tie) continue;
      note.span += spanOf(next);
    }
    notes.push_back(note);
  }
  return notes;
}

// MODEL -> BYTES -> MODEL, the trip an export makes. `layoutImageLessSequence` is the pass every
// exporter runs before `encode`; the image address is the one tests/nes_notes.cpp uses.
bool roundTrip(const akao::Sequence& model, akao::Sequence& decoded) {
  akao::Sequence copy = model;
  akao::layoutImageLessSequence(copy);
  akao::EncodeReport report;
  const auto bytes = akao::encode(copy, &report);
  if (!bytes.ok()) return false;
  const auto back = akao::decode(bytes.value, 0x800110C0);
  if (!back.ok()) return false;
  decoded = back.value;
  return true;
}

std::string describe(const ModelNote& n) {
  return "tick " + std::to_string(n.tick) + " key " + std::to_string(n.key) + " span " +
         std::to_string(n.span);
}

// Tick for tick, key for key, span for span.
bool sameNotes(const std::vector<ModelNote>& a, const std::vector<ModelNote>& b, std::string* why) {
  if (a.size() != b.size()) {
    *why = std::to_string(a.size()) + " notes went in, " + std::to_string(b.size()) + " came out";
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i].tick != b[i].tick || a[i].key != b[i].key || a[i].span != b[i].span) {
      *why = "note " + std::to_string(i) + ": " + describe(a[i]) + " became " + describe(b[i]);
      return false;
    }
  }
  return true;
}

// THE HUB'S OWN EVENT SHAPES (nes_hub.cpp): a rest carries its span in `deltaTime` and `duration`, a
// note's level is written BEFORE the note on the same tick, and FF3's envelope level lands with opcode 0.
akao::Sequence syntheticHub() {
  akao::Sequence hub;
  hub.driver = akao::SourceDriver::Nes;
  akao::Track track;
  const auto rest = [&](std::int32_t at, std::int32_t span) {
    akao::Event e;
    e.category = akao::Category::Rest;
    e.mnemonic = "Rest";
    e.opcode = 0xC5;
    e.tick = at;
    e.deltaTime = span;
    e.duration = span;
    track.events.push_back(e);
  };
  const auto level = [&](std::int32_t at, int operand) {
    akao::Event e;
    e.category = akao::Category::Control;
    e.mnemonic = "Volume";
    e.opcode = 0;
    e.tick = at;
    e.operand = operand;
    e.operandBytes = 1;
    track.events.push_back(e);
  };
  const auto note = [&](std::int32_t at, int key, std::int32_t span) {
    akao::Event e;
    e.category = akao::Category::Note;
    e.mnemonic = "Note";
    e.opcode = 0x2E;
    e.tick = at;
    e.deltaTime = span;
    e.duration = span;
    e.key = key;
    track.events.push_back(e);
  };
  rest(0, 36);
  rest(36, 6);
  rest(42, 4);
  // ELIA, SQUARE 1, TICKS 162-180 OF THE SOURCE (`rest 3 | rest 2 | G 1 | F 12`): one grace note a
  // tone above the F it slurs into, one NES frame long.
  level(46, 60);
  note(46, 79, 2);
  level(48, 90);
  note(48, 77, 24);
  level(72, 90);
  note(72, 76, 24);
  // A SPAN THE GREEDY SPLIT MISSED: 18 is 12 + 6, and "largest entry that fits" wrote 16 and lost 2.
  level(96, 90);
  note(96, 74, 18);
  // FF2 "SOUND EFFECT 5": one-frame notes back to back, each starting where the last one ends.
  level(114, 80);
  note(114, 72, 2);
  note(116, 74, 2);
  note(118, 76, 2);
  level(120, 90);
  note(120, 77, 24);
  akao::Event end;
  end.category = akao::Category::End;
  end.mnemonic = "End";
  end.opcode = 0xFF;
  end.tick = 144;
  track.events.push_back(end);
  hub.tracks.push_back(track);
  return hub;
}

int gateSynthetic() {
  std::printf(" synthetic: a one-frame grace note, a run of them, and an 18-tick span\n");
  const akao::Sequence hub = syntheticHub();
  const nes::NesTargetSong target = nes::nesToAkao(hub, {}, nes::NesTargetOptions{});
  const akao::Track& track = target.sequence.tracks[0];

  const ModelNote want[] = {
      {46, 79, 2},   {48, 77, 24}, {72, 76, 24}, {96, 74, 18},
      {114, 72, 2},  {116, 74, 2}, {118, 76, 2}, {120, 77, 24},
  };
  const std::vector<ModelNote> got = modelNotesOf(track);
  checkEq(got.size(), 8, "the target carries all eight notes");
  for (std::size_t i = 0; i < got.size() && i < 8; ++i) {
    const bool same = got[i].tick == want[i].tick && got[i].key == want[i].key &&
                      got[i].span == want[i].span;
    check(same, "target note " + std::to_string(i) + " is " + describe(want[i]) + ", got " +
                    describe(got[i]));
  }
  checkEq(track.endTick, 144, "the track still ends at tick 144 - nothing was borrowed or stretched");
  checkEq(target.tally.ticksNotRepresentable, 0, "no tick of any span is lost");

  // THE CUE IS THE NOTE'S OWN: a two-tick note is preceded, among the controls on its tick, by
  // `0xA2 NextNoteLength` whose operand is the span.
  int cued = 0;
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    const akao::Event& e = track.events[i];
    if (e.category != akao::Category::Note || spanOf(e) >= 3) continue;
    for (std::size_t j = i; j-- > 0;) {
      const akao::Event& p = track.events[j];
      if (p.category == akao::Category::Note || p.category == akao::Category::Rest ||
          p.category == akao::Category::Tie) {
        break;
      }
      if (p.opcode == 0xA2 && p.operand == spanOf(e)) {
        ++cued;
        break;
      }
    }
  }
  checkEq(cued, 4, "each two-tick note is written through a NextNoteLength cue carrying its span");

  // AND THE BYTES SAY THE SAME: what an export writes, read back by the format's own decoder.
  akao::Sequence decoded;
  const bool tripped = roundTrip(target.sequence, decoded);
  check(tripped, "the target encodes and decodes");
  if (tripped) {
    std::string why;
    const bool same = sameNotes(got, modelNotesOf(decoded.tracks[0]), &why);
    check(same, "the exported bytes carry the same notes (" + why + ")");
  }
  return g_failures;
}

// EVERY SONG OF THE THREE ROMS: the hub's notes against the target's, and nothing unrepresentable.
int gateCorpus(const std::string& dir) {
  struct Game {
    const char* file;
    const char* name;
  };
  const Game games[] = {
      {"Final Fantasy (USA).nes", "ff1"},
      {"Final Fantasy II (USA) (Proto).nes", "ff2"},
      {"Final Fantasy III (Japan).nes", "ff3"},
  };
  long long songs = 0;
  long long notes = 0;
  long long shortNotes = 0;
  long long unrepresentable = 0;
  std::vector<std::string> mismatches;
  for (const Game& game : games) {
    std::vector<std::uint8_t> rom;
    if (!readFile(dir + "/" + game.file, rom)) continue;
    const nes::NesRomProbe probe = nes::probeNesRom(rom);
    if (probe.game == nes::NesGame::Unknown) continue;
    for (int song = 0; song < probe.songCount; ++song) {
      Stages s;
      if (probe.game == nes::NesGame::Ff3) {
        s = stagesFor(rom, song);
      } else if (!stagesForFf1Ff2(rom, probe, song, s)) {
        continue;
      }
      if (!s.ok) continue;
      ++songs;
      unrepresentable += s.target.tally.ticksNotRepresentable;
      for (std::size_t t = 0; t < s.hub.sequence.tracks.size() && t < s.target.sequence.tracks.size();
           ++t) {
        const akao::Track& hubTrack = s.hub.sequence.tracks[t];
        // A NOISE NOTE'S KEY IS A PERIOD CODE the codec moves onto the noise voice's own record, and an
        // FF1 note under the octave-mask bug has no pitch at all (it is dropped with a loss entry), so
        // those are compared by tick and span, and not at all.
        const bool noise = std::any_of(hubTrack.events.begin(), hubTrack.events.end(), [](const akao::Event& e) {
          return e.mnemonic != nullptr && std::string_view(e.mnemonic) == "NoiseOn";
        });
        std::vector<ModelNote> hubNotes;
        for (ModelNote n : modelNotesOf(hubTrack)) {
          if (n.key < 0) continue;
          if (noise) n.key = 0;
          hubNotes.push_back(n);
        }
        std::vector<ModelNote> targetNotes;
        for (ModelNote n : modelNotesOf(s.target.sequence.tracks[t])) {
          if (noise) n.key = 0;
          targetNotes.push_back(n);
        }
        notes += static_cast<long long>(hubNotes.size());
        for (const ModelNote& n : hubNotes) {
          if (n.span < 3) ++shortNotes;
        }
        std::string why;
        if (!sameNotes(hubNotes, targetNotes, &why) && mismatches.size() < 12) {
          mismatches.push_back(std::string(game.name) + " song " + std::to_string(song) + " track " +
                               std::to_string(t + 1) + ": " + why);
        }
      }
    }
  }
  std::printf(" corpus: %lld songs, %lld notes, %lld of them below the delta table's smallest entry\n",
              songs, notes, shortNotes);
  check(songs >= 100, "the three ROMs were all read");
  check(shortNotes >= 120, "the corpus contains the one-frame grace notes this is about");
  checkEq(unrepresentable, 0, "no tick of any span in any song is lost");
  for (const std::string& m : mismatches) check(false, "hub vs target: " + m);
  check(mismatches.empty(), "every hub note is in its target, at its tick, with its span");
  return g_failures;
}

// ELIA, THE SONG THAT WAS REPORTED - and the exported bytes, read back.
int gateElia(std::span<const std::uint8_t> ff3) {
  std::printf(" Elia (FF3 song 3): the six grace notes, and the exported bytes\n");
  Stages s = stagesFor(ff3, 3);
  if (!s.ok) {
    check(false, "Elia decodes: " + s.error);
    return g_failures;
  }
  const nes::NesTargetSong target = s.target;
  checkEq(s.target.tally.ticksNotRepresentable, 0, "Elia loses no tick");
  akao::Sequence decoded;
  const bool tripped = roundTrip(target.sequence, decoded);
  check(tripped, "Elia's target encodes and decodes");
  int graces = 0;
  for (std::size_t t = 0; t < s.hub.sequence.tracks.size(); ++t) {
    const std::vector<ModelNote> hubNotes = modelNotesOf(s.hub.sequence.tracks[t]);
    const std::vector<ModelNote> targetNotes = modelNotesOf(target.sequence.tracks[t]);
    for (const ModelNote& n : hubNotes) {
      if (n.span >= 3) continue;
      ++graces;
      const bool inTarget =
          std::any_of(targetNotes.begin(), targetNotes.end(), [&](const ModelNote& m) {
            return m.tick == n.tick && m.key == n.key && m.span == n.span;
          });
      check(inTarget, "the grace note " + describe(n) + " is in the target");
      if (!tripped || t >= decoded.tracks.size()) continue;
      const std::vector<ModelNote> back = modelNotesOf(decoded.tracks[t]);
      const bool inBytes = std::any_of(back.begin(), back.end(), [&](const ModelNote& m) {
        return m.tick == n.tick && m.key == n.key && m.span == n.span;
      });
      check(inBytes, "the grace note " + describe(n) + " is in the exported bytes");
    }
  }
  checkEq(graces, 6, "Elia has six one-frame grace notes");
  return g_failures;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 2 && std::strcmp(argv[1], "--corpus") == 0) {
    return corpus(AKSEQ_NES_DIR, argc >= 3 && std::strcmp(argv[2], "--detail") == 0);
  }
  if (argc == 1) {
    std::printf("nes_ff3_grace: the one-frame note the AKAO target could not write\n");
    const int synthetic = gateSynthetic();
    std::vector<std::uint8_t> ff3;
    if (!readFile(std::string(AKSEQ_NES_DIR) + "/Final Fantasy III (Japan).nes", ff3)) {
      std::printf("  no FF3 image under %s: the ROM part SKIPS\n", AKSEQ_NES_DIR);
      if (synthetic != 0) {
        std::printf("  %d failure(s)\n", g_failures);
        return 1;
      }
      return 3;
    }
    gateElia(ff3);
    gateCorpus(AKSEQ_NES_DIR);
    std::printf("  %d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
  }
  std::vector<std::uint8_t> rom;
  if (!readFile(std::string(AKSEQ_NES_DIR) + "/Final Fantasy III (Japan).nes", rom)) {
    std::printf("no FF3 image under %s: SKIP\n", AKSEQ_NES_DIR);
    return 3;
  }
  if (argc >= 3 && std::strcmp(argv[1], "--dump") == 0) {
    const int song = std::atoi(argv[2]);
    Stages s = stagesFor(rom, song);
    if (!s.ok) {
      std::printf("song %d did not decode: %s\n", song, s.error.c_str());
      return 1;
    }
    const int track = argc >= 4 ? std::atoi(argv[3]) : 1;
    int from = -1;
    int to = -1;
    if (argc >= 6) {
      from = std::atoi(argv[4]);
      to = std::atoi(argv[5]);
    }
    const bool everyEvent = argc >= 7 && std::strcmp(argv[6], "all") == 0;
    return dump(s, track, from, to, everyEvent);
  }
  if (argc >= 3 && std::strcmp(argv[1], "--census") == 0) {
    const int song = std::atoi(argv[2]);
    Stages s = stagesFor(rom, song);
    if (!s.ok) {
      std::printf("song %d did not decode: %s\n", song, s.error.c_str());
      return 1;
    }
    return census(s, song);
  }
  std::printf("usage: nes_ff3_grace [--dump <song> <track> [from to]] [--census <song>] [--corpus [--detail]]\n");
  return 2;
}
