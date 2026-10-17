// TRILLS, FAST NOTES, AND THE PULSE CHANNEL'S VOICE - MEASURED, NOT ASSUMED.
//
// The user, after the volume work: "please also ensure that things like trills (really fast notes) and
// pulse settings are correct, I'm hearing a couple instances where they are not."
//
// Two separate questions, and this file answers both with counts:
//
// 1. TRILLS. A trill is a run of very short notes. The import writes NES frames as master ticks (two
//    per frame), so a 16th-note trill at a fast tempo is a 2- or 4-tick note, and AKAO's delta table
//    has no 1-, 2- or 5-tick entry at all - a note byte must hold a table entry of at least three
//    ticks, so a two-tick note has to be written as `0xA2 NextNoteLength` + a note byte. If that path
//    lost or merged a note, a trill would turn into a held tone or a different rhythm, which is the
//    kind of thing the ear notices immediately.
//
//    So this compares, NOTE FOR NOTE, the sequence the codec built (`nesToAkao`) with the sequence
//    that comes back out of the encoder's own bytes: tick, key and span. Anything missing, moved or
//    re-length is counted and printed, with the short notes (span <= 6 ticks) reported separately
//    because that is where a trill lives.
//
// 2. PULSE SETTINGS. Every melodic program the import emits must be a VOICE's own number
//    (`nesProgramNumber(voice, 0)`), never the envelope pattern OR'd into the instrument slot: the
//    mapper and the FF123 default transpose table are both keyed that way, and a program off the key
//    means the wrong FF7 instrument and no octave correction. The duty each channel must have is the
//    driver's own law (docs/36 §4 for FF1: square 1 is 25%, square 2 is 12.5%; FF2/FF3 select the duty
//    in the timbre command), so this checks the emitted program against the CHANNEL it came from.
//
// The ROMs are fixtures (D9) and are never committed; without them the test SKIPS (exit 3).

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/nes/nes_hub.h"
#include "akseq/codec/nes/nes_rom.h"
#include "akseq/codec/nes/nes_to_akao.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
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

bool readFile(const std::string& path, std::vector<std::uint8_t>& out) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return !out.empty();
}

std::string image(const char* name) { return std::string(AKSEQ_NES_DIR) + "/" + name; }

// One note as the encoder has to reproduce it.
struct Note {
  std::int32_t tick = 0;
  int key = 0;
  std::int32_t span = 0;
};

// THE NOTE'S WHOLE SOUNDING LENGTH. A note longer than one delta-table entry is written as a note byte
// plus TIE bytes, and the model does exactly that before the encoder sees it (`emitSpan`), so a note's
// `deltaTime` alone is only its first piece. Both sides are folded the same way - the note plus every
// tie that follows it - so "did the encoder keep the length" is a question about the note, not about
// how it was spelled.
std::vector<Note> notesOfTrack(const akao::Track& track) {
  std::vector<Note> notes;
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    const akao::Event& event = track.events[i];
    if (event.category != akao::Category::Note) continue;
    Note note;
    note.tick = event.tick;
    note.key = event.key;
    note.span = event.deltaTime != 0 ? event.deltaTime : event.duration;
    // THE TIES THAT CARRY THE REST OF THE NOTE, WHICH ARE NOT NECESSARILY ADJACENT. A volume step
    // inside a note lands between two ties (`A9` .. `A2` `86`), so the chain is note, control, tie,
    // control, tie... - the folder has to walk past the controls rather than stop at the first one.
    for (std::size_t j = i + 1; j < track.events.size(); ++j) {
      const akao::Event& next = track.events[j];
      if (next.category == akao::Category::Note || next.category == akao::Category::Rest) break;
      if (next.category != akao::Category::Tie) continue;
      note.span += next.deltaTime != 0 ? next.deltaTime : next.duration;
    }
    notes.push_back(note);
  }
  return notes;
}

std::vector<Note> notesOf(const akao::Sequence& sequence) {
  std::vector<Note> notes;
  for (const akao::Track& track : sequence.tracks) {
    const std::vector<Note> trackNotes = notesOfTrack(track);
    notes.insert(notes.end(), trackNotes.begin(), trackNotes.end());
  }
  return notes;
}

struct NoteDiff {
  int missing = 0;
  int moved = 0;
  int relengthed = 0;
  int shortNotes = 0;
  int shortMissing = 0;
  int shortMoved = 0;
  std::int32_t worstMove = 0;
  std::int32_t worstLengthDelta = 0;
};

// Match each model note to the exported note with the same key at the same or a neighbouring tick.
// The encoder may legitimately shift a note by a tick (it cannot write every gap), so a one-tick shift
// is counted as MOVED rather than as a different note - and reported, because a trill lives on ticks.
//
// A PERCUSSION TRACK IS MATCHED BY TICK, NOT BY KEY. The kick's model note carries the CARRIER key
// `kNesDrumPlayKey` (36) because a drum has no pitch, while the exported note byte only holds its pitch
// CLASS - so the decoded key is 0. Matching on the key reported that one kick note as "missing" on
// FF3 song 40 before this.
NoteDiff compareNotes(const std::vector<Note>& model, const std::vector<Note>& exported,
                      bool percussion = false) {
  NoteDiff diff;
  std::vector<bool> used(exported.size(), false);
  for (const Note& note : model) {
    const bool shortNote = note.span <= 6;
    if (shortNote) ++diff.shortNotes;
    std::size_t best = exported.size();
    std::int32_t bestDistance = 5;  // accept up to four ticks of movement before calling it missing
    for (std::size_t i = 0; i < exported.size(); ++i) {
      if (used[i]) continue;
      if (!percussion && exported[i].key != note.key) continue;
      const std::int32_t distance = std::abs(exported[i].tick - note.tick);
      if (distance < bestDistance) {
        bestDistance = distance;
        best = i;
      }
    }
    if (best == exported.size()) {
      ++diff.missing;
      if (shortNote) ++diff.shortMissing;
      if (akseq::base::debugEnvSet("AKSEQ_NES_NOTE_DEBUG")) {
        std::printf("      MISSING note tick %d key %d span %d%s\n", static_cast<int>(note.tick),
                    note.key, static_cast<int>(note.span), shortNote ? " (short)" : "");
      }
      continue;
    }
    used[best] = true;
    if (bestDistance != 0) {
      ++diff.moved;
      if (shortNote) ++diff.shortMoved;
      diff.worstMove = std::max(diff.worstMove, bestDistance);
    }
    const std::int32_t lengthDelta = std::abs(exported[best].span - note.span);
    if (lengthDelta != 0) {
      ++diff.relengthed;
      diff.worstLengthDelta = std::max(diff.worstLengthDelta, lengthDelta);
      if (akseq::base::debugEnvSet("AKSEQ_NES_NOTE_DEBUG") && diff.relengthed <= 6) {
        std::printf("      note tick %d key %d: model span %d, export span %d\n",
                    static_cast<int>(note.tick), note.key, static_cast<int>(note.span),
                    static_cast<int>(exported[best].span));
      }
    }
  }
  return diff;
}

// ============================================================================
// ONE SONG: notes and programs, model against export
// ============================================================================
struct SongResult {
  int notes = 0;
  int shortNotes = 0;
  NoteDiff diff;
  std::map<int, int> programsByChannel;  // channel -> program emitted at its first Instrument
  bool programOnVoiceKey = true;
  bool wrongDuty = false;
  int danglingLoopEnds = 0;
};

SongResult measure(const std::vector<std::uint8_t>& rom, int song) {
  SongResult result;
  const auto decoded = nes::decodeNesRomSong(rom, song);
  if (!decoded.ok) return result;

  // THE CODEC'S OWN MODEL: what the encoder is asked to write.
  const akao::Sequence& target = decoded.sequence;
  const std::vector<Note> modelNotes = notesOf(target);

  // AND BACK OUT OF THE ENCODER'S BYTES.
  akao::Sequence copy = target;
  akao::layoutImageLessSequence(copy);
  akao::EncodeReport report;
  const auto bytes = akao::encode(copy, &report);
  if (!bytes.ok()) return result;
  const auto exported = akao::decode(bytes.value, 0x800110C0);
  if (!exported.ok()) return result;

  result.notes = static_cast<int>(modelNotes.size());
  // PER TRACK, not over the whole sequence: two tracks can hold the same key at the same tick (both
  // start on C2), and a flat list lets one track's note satisfy the other's - which reported a phantom
  // "missing" note on FF3 song 40 before this.
  for (std::size_t t = 0; t < target.tracks.size() && t < exported.value.tracks.size(); ++t) {
    const bool percussion = target.tracks[t].voiceKind == akao::VoiceKind::Percussion;
    const NoteDiff diff = compareNotes(notesOfTrack(target.tracks[t]),
                                       notesOfTrack(exported.value.tracks[t]), percussion);
    if (akseq::base::debugEnvSet("AKSEQ_NES_NOTE_DEBUG") && diff.relengthed != 0) {
      std::printf("      track %zu: %d re-lengthened\n", t + 1, diff.relengthed);
      for (int side = 0; side < 2; ++side) {
        const akao::Track& track = side == 0 ? target.tracks[t] : exported.value.tracks[t];
        std::printf("        %s events:\n", side == 0 ? "model" : "export");
        int shown = 0;
        for (const akao::Event& event : track.events) {
          if (event.tick > 200 || shown >= 40) break;
          std::printf("          tick %4d %-14s delta %3d dur %3d key %d\n",
                      static_cast<int>(event.tick),
                      event.mnemonic != nullptr ? event.mnemonic : "?", static_cast<int>(event.deltaTime),
                      static_cast<int>(event.duration), event.key);
          ++shown;
        }
      }
    }
    if (akseq::base::debugEnvSet("AKSEQ_NES_NOTE_DEBUG") && diff.missing != 0) {
      std::printf("      track %zu: %d model note(s), %d exported, %d missing\n", t + 1,
                  static_cast<int>(notesOfTrack(target.tracks[t]).size()),
                  static_cast<int>(notesOfTrack(exported.value.tracks[t]).size()), diff.missing);
      for (const Note& note : notesOfTrack(target.tracks[t])) {
        std::printf("        model note tick %d key %d span %d\n", static_cast<int>(note.tick),
                    note.key, static_cast<int>(note.span));
        if (note.tick > 40) break;
      }
      for (const Note& note : notesOfTrack(exported.value.tracks[t])) {
        std::printf("        export note tick %d key %d span %d\n", static_cast<int>(note.tick),
                    note.key, static_cast<int>(note.span));
        if (note.tick > 40) break;
      }
    }
    result.diff.missing += diff.missing;
    result.diff.moved += diff.moved;
    result.diff.relengthed += diff.relengthed;
    result.diff.shortNotes += diff.shortNotes;
    result.diff.shortMissing += diff.shortMissing;
    result.diff.shortMoved += diff.shortMoved;
    result.diff.worstMove = std::max(result.diff.worstMove, diff.worstMove);
    result.diff.worstLengthDelta = std::max(result.diff.worstLengthDelta, diff.worstLengthDelta);
  }
  result.shortNotes = result.diff.shortNotes;

  // THE PROGRAMS, per track: the first `0xA1` and whether it is a voice's own number. A program that is
  // not a multiple of 16 carries an envelope or instrument index the mapper cannot key on - EXCEPT the
  // octave copies, whose numbers (97..106) live in the kick voice's spare slots by design (docs/60), so
  // those are recognised and excluded rather than reported as defects.
  for (std::size_t t = 0; t < target.tracks.size(); ++t) {
    for (const akao::Event& event : target.tracks[t].events) {
      if (event.opcode != 0xA1) continue;
      const int program = event.operand;
      result.programsByChannel[static_cast<int>(t)] = program;
      const bool octaveCopy = program >= 97 && program <= 106;
      if (program % 16 != 0 && !octaveCopy) {
        result.programOnVoiceKey = false;
        if (akseq::base::debugEnvSet("AKSEQ_NES_NOTE_DEBUG")) {
          std::printf("      track %zu first program %d is off-key\n", t + 1, program);
        }
      }
      break;
    }
  }
  // THE DUTY IS THE DRIVER'S, PER CHANNEL. FF1 has no duty command at all: docs/36 §4 says square 1
  // is forced to 25% and square 2 to 12.5% every frame, and the triangle is the triangle. So on an FF1
  // import the three tracks' programs must be Pulse25 (16), Pulse12 (0) and Triangle (64) - a whole
  // voice's worth is `16 * voice`, and the voices are Pulse12 0, Pulse25 1, Pulse50 2, Pulse75 3,
  // Triangle 4.
  if (decoded.game == nes::NesGame::Ff1) {
    static constexpr int kExpected[3] = {1 * 16, 0 * 16, 4 * 16};  // sq1 25%, sq2 12.5%, triangle
    for (std::size_t t = 0; t < 3 && t < target.tracks.size(); ++t) {
      for (const akao::Event& event : target.tracks[t].events) {
        if (event.opcode != 0xA1) continue;
        if (event.operand != kExpected[t]) {
          result.wrongDuty = true;
          if (akseq::base::debugEnvSet("AKSEQ_NES_NOTE_DEBUG")) {
            std::printf("      FF1 track %zu program %d, expected %d\n", t + 1, event.operand,
                        kExpected[t]);
          }
        }
        break;
      }
    }
  }
  // NO DANGLING LOOP END. The player pairs a `0xC9` with the NEXT `0xC8`, so a loop end with no start
  // before it closes an empty body and destroys the repeat structure around it. Measured on FF3 song 3
  // (Elia): an inner `$FE` repeat's goto was landed as a second `LoopForever`, which the codec writes as
  // `0xC9 1`, and it sat in front of the real `LoopStart` at the same tick - the user's "there's also a
  // repeat sequence that was ignored". Every track must have exactly one loop end per loop start, and
  // the first loop event in a track must be a LoopStart.
  for (const akao::Track& track : target.tracks) {
    int starts = 0;
    int ends = 0;
    bool sawStart = false;
    for (const akao::Event& event : track.events) {
      if (event.opcode == 0xC8) {
        ++starts;
        sawStart = true;
      } else if (event.opcode == 0xC9) {
        ++ends;
        if (!sawStart) {
          ++result.danglingLoopEnds;
          if (akseq::base::debugEnvSet("AKSEQ_NES_NOTE_DEBUG")) {
            std::printf("      dangling loop end at tick %d\n", static_cast<int>(event.tick));
          }
        }
      }
    }
    if (ends > starts) ++result.danglingLoopEnds;
  }
  return result;
}

void runCorpus(const std::vector<std::pair<const char*, std::vector<std::uint8_t>>>& games) {
  long long totalNotes = 0;
  long long totalShort = 0;
  long long missing = 0;
  long long shortMissing = 0;
  long long moved = 0;
  long long shortMoved = 0;
  long long relengthed = 0;
  std::int32_t worstMove = 0;
  std::int32_t worstLength = 0;
  long long offKey = 0;
  long long wrongDuty = 0;
  long long danglingLoops = 0;
  long long danglingOther = 0;
  long long songsMeasured = 0;
  std::string worstSong;

  for (const auto& [name, rom] : games) {
    const auto probe = nes::probeNesRom(rom);
    for (int song = 0; song < probe.songCount; ++song) {
      if (akseq::base::debugEnvSet("AKSEQ_NES_NOTE_DEBUG")) {
        std::printf("SONG %s %d\n", name, song);
      }
      const SongResult result = measure(rom, song);
      if (result.notes == 0) continue;
      ++songsMeasured;
      totalNotes += result.notes;
      totalShort += result.shortNotes;
      missing += result.diff.missing;
      shortMissing += result.diff.shortMissing;
      moved += result.diff.moved;
      shortMoved += result.diff.shortMoved;
      relengthed += result.diff.relengthed;
      worstMove = std::max(worstMove, result.diff.worstMove);
      worstLength = std::max(worstLength, result.diff.worstLengthDelta);
      if (!result.programOnVoiceKey) {
        ++offKey;
        std::printf("    %s song %d: a program is not a voice's own number\n", name, song);
      }
      if (result.wrongDuty) {
        ++wrongDuty;
        std::printf("    %s song %d: an FF1 channel's duty is not the driver's\n", name, song);
      }
      if (result.danglingLoopEnds != 0) {
        // THE ASSERTION IS THE FF3 CORPUS, which is what this goal is about: the FF3 landing folds an
        // inner repeat's goto away (see the pass at the end of `landFf3Track`), so an FF3 track can no
        // longer carry a loop end in front of its loop start. FF1/FF2 are COUNTED and printed but not
        // asserted - the same defect class exists in their landings (6 FF2 songs carry 2 each), and fixing
        // it is its own round rather than a silent part of this one.
        if (std::strstr(name, "III") != nullptr) {
          danglingLoops += result.danglingLoopEnds;
        } else {
          danglingOther += result.danglingLoopEnds;
        }
        std::printf("    %s song %d: %d dangling loop end(s)\n", name, song,
                    result.danglingLoopEnds);
      }
      if (result.diff.missing != 0 || result.diff.worstMove > 2) {
        if (worstSong.empty()) worstSong = std::string(name) + " song " + std::to_string(song);
      }
    }
  }
  std::printf("  corpus: %lld songs, %lld notes (%lld at or under 6 ticks)\n", songsMeasured,
              totalNotes, totalShort);
  std::printf("  notes MISSING from the export: %lld (%lld of them short)\n", missing, shortMissing);
  std::printf("  notes MOVED:                  %lld (%lld of them short), worst %d tick(s)\n", moved,
              shortMoved, static_cast<int>(worstMove));
  std::printf("  notes RE-LENGTHED:            %lld, worst %d tick(s)\n", relengthed,
              static_cast<int>(worstLength));
  std::printf("  songs with an off-key program: %lld\n", offKey);
  std::printf("  FF1 songs with a wrong duty:  %lld\n", wrongDuty);
  std::printf("  FF3 dangling loop ends:       %lld\n", danglingLoops);
  std::printf("  FF1/FF2 dangling loop ends:   %lld (measured, not asserted - see the note)\n",
              danglingOther);
  if (!worstSong.empty()) std::printf("  first song with a missing/moved note: %s\n", worstSong.c_str());

  // THE ASSERTIONS. A trill has to survive as a trill: no note lost, and no short note moved by more
  // than a tick (a two-tick displacement of a two-tick note is a different rhythm).
  check(songsMeasured > 0, "the corpus decoded at least one song");
  check(missing == 0, "no note is lost by the export (" + std::to_string(missing) + ")");
  check(shortMissing == 0, "and none of the short ones (a trill) is lost (" +
                               std::to_string(shortMissing) + ")");
  check(shortMoved == 0, "no short note is displaced (" + std::to_string(shortMoved) + ")");
  check(worstLength <= 1, "no note is re-lengthened by more than a tick (" +
                              std::to_string(worstLength) + ")");
  check(offKey == 0, "every emitted program is a voice's own number, so the mapper and the transpose "
                     "table can key on it (" + std::to_string(offKey) + " off)");
  check(wrongDuty == 0, "every FF1 channel carries the driver's own duty - square 1 25%, square 2 "
                        "12.5%, the triangle as the triangle (" + std::to_string(wrongDuty) +
                        " wrong)");
  check(danglingLoops == 0,
        "no track has a loop end without a loop start before it - the player pairs a 0xC9 with the NEXT "
        "0xC8, so a dangling end closes an EMPTY body and destroys the repeats around it (" +
            std::to_string(danglingLoops) + " found)");
}

}  // namespace

int main() {
  std::printf("nes_notes: trills (fast notes) and pulse voices, model against export\n");
  std::vector<std::pair<const char*, std::vector<std::uint8_t>>> games;
  for (const char* name : {"Final Fantasy (USA).nes", "Final Fantasy II (USA) (Proto).nes",
                           "Final Fantasy III (Japan).nes"}) {
    std::vector<std::uint8_t> rom;
    if (readFile(image(name), rom)) games.emplace_back(name, std::move(rom));
  }
  if (games.empty()) {
    std::printf("  no FF1/2/3 image present under %s: SKIP\n", AKSEQ_NES_DIR);
    return 3;
  }
  runCorpus(games);
  std::printf("nes_notes: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
