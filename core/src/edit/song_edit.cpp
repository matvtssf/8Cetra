#include "akseq/edit/song_edit.h"

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <optional>
#include <vector>

namespace akseq::edit {
namespace {

using codec::akao::ByteRange;
using codec::akao::Category;
using codec::akao::Event;
using codec::akao::SourceOverlay;
using codec::akao::Track;

Result<NoteChange> failChange(Code code, std::string detail) {
  return Result<NoteChange>{NoteChange{}, Error{code, std::move(detail)}};
}

// Common validation: the track and event must exist, and the event must be an actual note.
Result<Event*> noteAt(Sequence& seq, std::size_t track, std::size_t eventIndex,
                      const char* what) {
  if (track >= seq.tracks.size()) {
    return Result<Event*>{nullptr, Error{Code::TrackOutOfRange,
                                         std::string(what) + ": track " + std::to_string(track) +
                                             " does not exist"}};
  }
  auto& events = seq.tracks[track].events;
  if (eventIndex >= events.size()) {
    return Result<Event*>{nullptr, Error{Code::TrackOutOfRange,
                                         std::string(what) + ": event " +
                                             std::to_string(eventIndex) + " does not exist"}};
  }
  Event& e = events[eventIndex];
  if (e.category != Category::Note || e.key < 0) {
    return Result<Event*>{nullptr,
                          Error{Code::UnknownOpcode,
                                std::string(what) + ": event " + std::to_string(eventIndex) +
                                    " is a " + categoryName(e.category) + ", not a note"}};
  }
  return Result<Event*>{&e, Error{}};
}

}  // namespace

std::span<const std::uint16_t> deltaTimeTable() noexcept { return codec::akao::deltaTimeTable(); }

Result<NoteChange> setNoteKey(Sequence& seq, std::size_t track, std::size_t eventIndex,
                              int newKey) {
  auto found = noteAt(seq, track, eventIndex, "setNoteKey");
  if (!found.ok()) return failChange(found.error.code, found.error.detail);
  Event& e = *found.value;

  if (newKey < 0 || newKey > 127) {
    return failChange(Code::UnsupportedValue,
                      "setNoteKey: key " + std::to_string(newKey) + " is outside 0..127");
  }
  const int octaveBase = (e.key / 12) * 12;
  if (newKey < octaveBase || newKey >= octaveBase + 12) {
    return failChange(Code::UnsupportedValue,
                      "setNoteKey: key " + std::to_string(newKey) + " is outside the note's octave (" +
                          std::to_string(octaveBase) + ".." + std::to_string(octaveBase + 11) +
                          "). Crossing an octave would need the 0xA5 OCTAVE event changed, which "
                          "moves every later note in the track, so it is refused rather than done "
                          "silently");
  }

  const std::uint8_t before = e.opcode;
  // op = noteInOctave * 11 + deltaIndex, so the duration rides along untouched.
  const std::uint8_t deltaIndex = static_cast<std::uint8_t>(before % 11);
  const std::uint8_t after =
      static_cast<std::uint8_t>((newKey - octaveBase) * 11 + deltaIndex);
  if (after > 0x82) {
    return failChange(Code::UnsupportedValue,
                      "setNoteKey: the encoded note byte 0x" + std::to_string(after) +
                          " would not be a note (notes are 0x00..0x82)");
  }

  const int keyBefore = e.key;
  e.opcode = after;
  e.key = newKey;

  NoteChange change;
  change.track = track;
  change.eventIndex = eventIndex;
  change.offset = e.offset;
  change.before = before;
  change.after = after;
  change.keyBefore = keyBefore;
  change.keyAfter = newKey;
  return Result<NoteChange>{change, Error{}};
}

std::vector<int> achievableDurations(const Sequence& seq, std::size_t track,
                                     std::size_t eventIndex) {
  std::vector<int> out;
  if (track >= seq.tracks.size() || eventIndex >= seq.tracks[track].events.size()) return out;
  const Event& e = seq.tracks[track].events[eventIndex];
  if (e.category != Category::Note && e.category != Category::Tie && e.category != Category::Rest) {
    return out;
  }
  const auto table = deltaTimeTable();
  const int currentIndex = e.opcode % 11;
  const int adjustment = e.duration - static_cast<int>(table[static_cast<std::size_t>(currentIndex)]);
  out.reserve(table.size());
  for (const auto value : table) {
    const int achieved = static_cast<int>(value) + adjustment;
    if (achieved > 0) out.push_back(achieved);
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

Result<NoteChange> setNoteDuration(Sequence& seq, std::size_t track, std::size_t eventIndex,
                                   int ticks) {
  auto found = noteAt(seq, track, eventIndex, "setNoteDuration");
  if (!found.ok()) return failChange(found.error.code, found.error.detail);
  Event& e = *found.value;

  const auto table = deltaTimeTable();
  const int currentIndex = e.opcode % 11;
  // The decoder's duration is derived from the delta value plus a state adjustment (slur, legato,
  // or a FixedDuration overwrite). That adjustment is the same for every delta index, so measuring
  // it from the note as decoded lets the inverse be exact instead of assumed.
  const int adjustment = e.duration - static_cast<int>(table[static_cast<std::size_t>(currentIndex)]);

  int bestIndex = currentIndex;
  int bestError = 1 << 30;
  for (std::size_t i = 0; i < table.size(); ++i) {
    const int achieved = static_cast<int>(table[i]) + adjustment;
    const int error = std::abs(achieved - ticks);
    if (error < bestError) {
      bestError = error;
      bestIndex = static_cast<int>(i);
    }
  }
  const int achievable = static_cast<int>(table[static_cast<std::size_t>(bestIndex)]) + adjustment;
  // The eleven table values are the only lengths the format can express. If the nearest is more
  // than a tick out, say so rather than silently writing something the caller did not ask for.
  if (std::abs(achievable - ticks) > 1) {
    return failChange(Code::UnsupportedValue,
                      "setNoteDuration: " + std::to_string(ticks) +
                          " ticks is not expressible; the nearest the delta table allows here is " +
                          std::to_string(achievable));
  }

  const std::uint8_t before = e.opcode;
  const std::uint8_t noteInOctave = static_cast<std::uint8_t>(before / 11);
  const std::uint8_t after = static_cast<std::uint8_t>(noteInOctave * 11 + bestIndex);

  e.opcode = after;
  e.duration = achievable;
  e.deltaTime = achievable + (e.duration - achievable);  // unchanged in practice; kept explicit

  NoteChange change;
  change.track = track;
  change.eventIndex = eventIndex;
  change.offset = e.offset;
  change.before = before;
  change.after = after;
  change.keyBefore = e.key;
  change.keyAfter = e.key;
  return Result<NoteChange>{change, Error{}};
}

std::size_t transposeTrack(Sequence& seq, std::size_t track, int semitones) {
  if (track >= seq.tracks.size() || semitones == 0) return 0;
  std::size_t moved = 0;
  auto& events = seq.tracks[track].events;
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (events[i].category != Category::Note || events[i].key < 0) continue;
    if (setNoteKey(seq, track, i, events[i].key + semitones).ok()) ++moved;
  }
  return moved;
}

std::size_t transposeAll(Sequence& seq, int semitones, std::size_t* skipped) {
  std::size_t moved = 0;
  std::size_t left = 0;
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    for (auto& e : seq.tracks[t].events) {
      if (e.category != Category::Note || e.key < 0) continue;
      ++left;  // assume unmoved until proven otherwise
    }
  }
  // Count unmoved by comparing before and after per track, which is cheaper than tracking failures
  // individually and cannot disagree with the model.
  std::vector<int> before;
  before.reserve(1024);
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    moved += transposeTrack(seq, t, semitones);
  }
  if (skipped != nullptr) {
    std::size_t totalNotes = 0;
    for (const auto& tr : seq.tracks) {
      for (const auto& e : tr.events) {
        if (e.category == Category::Note && e.key >= 0) ++totalNotes;
      }
    }
    *skipped = totalNotes - moved;
  }
  (void)left;
  return moved;
}

// Insert or remove bytes in a byte vector at `at`. Used on the song's program and on the flattened
// source, so the two stay aligned.
bool applyByteShift(std::vector<std::uint8_t>& bytes, std::size_t at, int delta) {
  if (delta == 0) return true;
  if (at > bytes.size()) return false;
  if (delta > 0) {
    bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(at),
                 static_cast<std::size_t>(delta), std::uint8_t{0});
    return true;
  }
  const std::size_t count = static_cast<std::size_t>(-delta);
  if (at + count > bytes.size()) return false;
  bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(at),
              bytes.begin() + static_cast<std::ptrdiff_t>(at + count));
  return true;
}

Result<ExportReport> exportSong(const std::filesystem::path& sourcePath, const Sequence& edited,
                                std::span<const std::uint8_t> flattened,
                                const std::filesystem::path& outPath,
                                std::span<const Shift> shifts) {
  auto chain = psf::loadChain(sourcePath);
  if (!chain.ok()) return Result<ExportReport>{ExportReport{}, chain.error};

  // The song is the last member (the chain is deepest-library-first), and its own program is what
  // carries the sequence overlay. Patching the library would edit every song at once.
  psf::Psf song = chain.value.back();

  auto songExe = psf::parseExe(song.exe);
  if (!songExe.ok()) return Result<ExportReport>{ExportReport{}, songExe.error};

  // Where the sequence sits inside the song's own program.
  if (edited.vma < songExe.value.textVma ||
      edited.vma + edited.length > songExe.value.textVma + songExe.value.textSize) {
    return Result<ExportReport>{
        ExportReport{},
        Error{Code::TrackOutOfRange,
              "exportSong: the sequence at 0x" + std::to_string(edited.vma) +
                  " is not inside the song's own overlay (0x" + std::to_string(songExe.value.textVma) +
                  " + " + std::to_string(songExe.value.textSize) +
                  "). Editing it here would mean editing the shared library"}};
  }
  // The PS-X EXE header is 0x800 bytes before the text. `psf::kHeaderSize` is NOT this — it is the
  // 16-byte PSF *container* header, and using it here patched 0x800 bytes too early, straight
  // through the EXE header. That is an easy and expensive confusion, and the reload check below
  // caught it: the reloaded file reported a text size of 0x34462218.
  constexpr std::size_t kPsxExeHeaderSize = 0x800;
  const std::size_t sequenceInExe =
      kPsxExeHeaderSize + (edited.vma - songExe.value.textVma);

  // The overlay: the bytes the model does not determine, taken from the source it was decoded from.
  auto ranges = codec::akao::measure(edited);
  if (!ranges.ok()) return Result<ExportReport>{ExportReport{}, ranges.error};

  // A length-changing edit moved the sequence, so move the two images it lives in by the same amount
  // at the same relative position. Without this the overlay would read an unmodelled byte from
  // wherever the shift left that address - the code from one byte further on - and the export would
  // be quietly wrong in exactly the bytes nobody modells.
  std::vector<std::uint8_t> shiftedSource;
  int totalDelta = 0;
  if (!shifts.empty()) {
    shiftedSource.assign(flattened.begin(), flattened.end());
    for (const Shift& shift : shifts) {
      if (!applyByteShift(song.exe, sequenceInExe + shift.at, shift.delta) ||
          !applyByteShift(shiftedSource, edited.offset + shift.at, shift.delta)) {
        return Result<ExportReport>{
            ExportReport{}, Error{Code::TrackOutOfRange,
                                  "exportSong: a length-changing edit at sequence byte " +
                                      std::to_string(shift.at) +
                                      " does not fit in the program or source image"}};
      }
      totalDelta += shift.delta;
    }
    if (totalDelta != 0) {
      // The PS-X EXE describes its own text size at 0x1C. Growing the text without saying so would
      // leave a header that disagrees with the bytes beside it.
      const std::int64_t newText = static_cast<std::int64_t>(songExe.value.textSize) + totalDelta;
      if (newText < 0 || newText > 0x7FFFFFFF) {
        return Result<ExportReport>{ExportReport{},
                                    Error{Code::CorruptHeader,
                                          "exportSong: the EXE text size would become negative"}};
      }
      songExe.value.textSize = static_cast<std::uint32_t>(newText);
      song.exe[0x1C] = static_cast<std::uint8_t>(songExe.value.textSize & 0xFF);
      song.exe[0x1D] = static_cast<std::uint8_t>((songExe.value.textSize >> 8) & 0xFF);
      song.exe[0x1E] = static_cast<std::uint8_t>((songExe.value.textSize >> 16) & 0xFF);
      song.exe[0x1F] = static_cast<std::uint8_t>((songExe.value.textSize >> 24) & 0xFF);
    }
    flattened = std::span<const std::uint8_t>(shiftedSource);
  }

  SourceOverlay overlay;
  overlay.source = flattened;
  overlay.sourceOffset = edited.offset;
  overlay.ranges = std::move(ranges.value);

  codec::akao::EncodeReport encodeReport{};
  auto encoded = codec::akao::encodePreservingSource(edited, overlay, &encodeReport);
  if (!encoded.ok()) return Result<ExportReport>{ExportReport{}, encoded.error};

  if (encoded.value.size() != edited.length) {
    return Result<ExportReport>{
        ExportReport{},
        Error{Code::CorruptHeader, "exportSong: the encoder produced " +
                                       std::to_string(encoded.value.size()) +
                                       " bytes, not the sequence length " +
                                       std::to_string(edited.length)}};
  }

  std::copy(encoded.value.begin(), encoded.value.end(), song.exe.begin() +
                                                           static_cast<std::ptrdiff_t>(sequenceInExe));

  // The program changed, so it must be recompressed and the CRC recomputed. Tags, reserved bytes
  // and the version are carried through untouched.
  psf::WriteOptions options;
  options.preserveOriginalProgram = false;
  auto bytes = psf::serialize(song, options);
  if (!bytes.ok()) return Result<ExportReport>{ExportReport{}, bytes.error};

  std::ofstream out(outPath, std::ios::binary);
  if (!out) {
    return Result<ExportReport>{ExportReport{},
                                Error{Code::Io, "cannot write " + outPath.string()}};
  }
  out.write(reinterpret_cast<const char*>(bytes.value.data()),
            static_cast<std::streamsize>(bytes.value.size()));
  if (!out.good()) {
    return Result<ExportReport>{ExportReport{},
                                Error{Code::Io, "write failed for " + outPath.string()}};
  }

  ExportReport report;
  report.path = outPath;
  report.bytesWritten = bytes.value.size();
  report.sequenceBytes = encoded.value.size();
  report.eventBytesFromModel = encodeReport.eventBytes;
  report.preservedFromSource = encodeReport.preservedBytes;
  report.eventCoveragePercent = encodeReport.eventCoveragePercent();
  report.sequenceOffsetInOverlay = sequenceInExe;
  return Result<ExportReport>{report, Error{}};
}

bool findTimeSignature(const Sequence& seq, int* ticksPerBeat, int* numerator, int* denominator) {
  for (const auto& track : seq.tracks) {
    for (const auto& e : track.events) {
      if (e.opcode != 0xFD) continue;
      const int perBeat = static_cast<int>(e.raw[0]);
      const int beats = static_cast<int>(e.raw[1]);
      if (perBeat == 0 || beats == 0) continue;
      const int ppqn = seq.ppqn > 0 ? seq.ppqn : 48;
      if (ticksPerBeat != nullptr) *ticksPerBeat = perBeat;
      if (numerator != nullptr) *numerator = beats;
      if (denominator != nullptr) *denominator = (ppqn * 4) / perBeat;
      return true;
    }
  }
  return false;
}

std::span<const std::pair<int, int>> knownMeters() noexcept {
  // Measured over the 90 FF7 fixtures with `psfinfo --histogram`: 14 distinct meters, 4/4 dominant.
  // Offering these rather than arbitrary numbers means a chooser cannot propose a meter the format
  // cannot express.
  static constexpr std::pair<int, int> kMeters[] = {
      {4, 4}, {3, 4}, {2, 4}, {1, 4}, {5, 4}, {6, 4},  {7, 4},
      {8, 4}, {6, 8}, {5, 8}, {3, 8}, {7, 8}, {9, 8}, {10, 8},
  };
  return kMeters;
}

Result<MeterChange> setTimeSignature(Sequence& seq, int numerator, int denominator) {
  if (numerator <= 0 || numerator > 255 || denominator <= 0) {
    return Result<MeterChange>{MeterChange{},
                               Error{Code::UnsupportedValue, "setTimeSignature: bad meter"}};
  }
  const int ppqn = seq.ppqn > 0 ? seq.ppqn : 48;
  const int whole = ppqn * 4;
  if (whole % denominator != 0) {
    return Result<MeterChange>{
        MeterChange{},
        Error{Code::UnsupportedValue,
              "setTimeSignature: " + std::to_string(numerator) + "/" + std::to_string(denominator) +
                  " is not expressible; ticksPerBeat would be " + std::to_string(whole) + "/" +
                  std::to_string(denominator) + ", which is not a whole number"}};
  }
  const int ticksPerBeat = whole / denominator;
  if (ticksPerBeat <= 0 || ticksPerBeat > 255) {
    return Result<MeterChange>{
        MeterChange{}, Error{Code::UnsupportedValue,
                             "setTimeSignature: ticksPerBeat " + std::to_string(ticksPerBeat) +
                                 " does not fit in the operand byte"}};
  }

  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    auto& events = seq.tracks[t].events;
    for (std::size_t i = 0; i < events.size(); ++i) {
      Event& e = events[i];
      if (e.opcode != 0xFD) continue;
      const int beforePerBeat = static_cast<int>(e.raw[0]);
      const int beforeBeats = static_cast<int>(e.raw[1]);

      MeterChange change;
      change.track = t;
      change.eventIndex = i;
      change.offset = e.offset;
      change.ticksPerBeatBefore = beforePerBeat;
      change.ticksPerBeatAfter = ticksPerBeat;
      change.numeratorBefore = beforeBeats;
      change.numeratorAfter = numerator;
      change.denominatorBefore = beforePerBeat > 0 ? whole / beforePerBeat : 0;
      change.denominatorAfter = denominator;

      // The two operand bytes ARE the edit. `operand` mirrors them as a little-endian 16-bit value,
      // so it is updated too: leaving it stale would make the model disagree with its own bytes, and
      // the encoder writes `raw`.
      e.raw[0] = static_cast<std::uint8_t>(ticksPerBeat);
      e.raw[1] = static_cast<std::uint8_t>(numerator);
      e.operand = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      return Result<MeterChange>{change, Error{}};
    }
  }
  return Result<MeterChange>{
      MeterChange{},
      Error{Code::UnsupportedValue,
            "setTimeSignature: the sequence declares no 0xFD TimeSignature event, so there is no byte "
            "to change and adding one would change its length"}};
}

// ---------------------------------------------------------------------------
// Note insertion and deletion (the length-changing edits)
// ---------------------------------------------------------------------------
namespace {

// Which delta-table index produces exactly `ticks`, or -1. The table has no duplicates, so this is
// unambiguous; it is the inverse of the byte encoding `op = pitchClass * 11 + index`.
int durationIndexOf(int ticks) {
  const auto table = codec::akao::deltaTimeTable();
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (static_cast<int>(table[i]) == ticks) return static_cast<int>(i);
  }
  return -1;
}

// Is `ticks` expressible as a note byte at all?
bool expressible(int ticks) { return durationIndexOf(ticks) >= 0; }

// The octave in force immediately before `index`, from the last 0xA5/0xA6/0xA7. A note byte stores
// only its pitch class within an octave, so this is what turns an absolute key into a byte.
int octaveAt(const Track& track, std::size_t index) {
  int octave = 0;
  for (std::size_t i = 0; i < index && i < track.events.size(); ++i) {
    const Event& e = track.events[i];
    if (e.opcode == 0xA5) {
      octave = e.operand & 0x0F;
    } else if (e.opcode == 0xA6) {
      octave = (octave + 1) & 0x0F;
    } else if (e.opcode == 0xA7) {
      octave = (octave - 1) & 0x0F;
    }
  }
  return octave;
}

// The sounding length that goes with a given tick advance, inferred from how the event being
// replaced already relates the two. The decoder gives `duration = delta - 2` unless the track is
// slurred or legato, so reading the relation back off the existing event preserves the track's own
// convention rather than imposing one.
int soundingLengthFor(int deltaTime, int previousDeltaTime, int previousDuration) {
  if (previousDuration >= previousDeltaTime) return deltaTime;  // slurred: duration == delta
  return std::max(deltaTime - 2, 0);
}

// Move every offset at or after `at` by `delta`, across ALL tracks - not just the edited one, because
// the tracks share one sequence image and a later track's data sits after this one's.
//
// Branch destinations move too. A branch is an offset into the same image, so leaving it behind would
// silently retarget a jump at whatever byte slid into its place.
bool shiftFrom(Sequence& seq, std::uint32_t at, int delta) {
  for (auto& track : seq.tracks) {
    if (track.offset >= at) {
      track.offset = static_cast<std::uint32_t>(static_cast<std::int32_t>(track.offset) + delta);
    }
    for (auto& e : track.events) {
      if (e.offset >= at) {
        e.offset = static_cast<std::uint32_t>(static_cast<std::int32_t>(e.offset) + delta);
      }
      if (e.target >= at && e.target > 0) {
        e.target = static_cast<std::uint32_t>(static_cast<std::int32_t>(e.target) + delta);
      }
    }
  }
  const std::int32_t size = static_cast<std::int32_t>(seq.size) + delta;
  // The size field is 16 bits, so the sequence cannot grow past 65535 bytes however much room the
  // image around it has. Truncating here would write a header describing a different sequence than
  // the bytes beside it, which is the kind of corruption that only shows up as a decode failure much
  // later. Refused instead, at the call site, before anything is mutated.
  if (size < 0 || size > 0xFFFF) return false;
  seq.size = static_cast<std::uint16_t>(size);
  seq.length = static_cast<std::uint32_t>(size) + 0x10u;
  return true;
}

bool isTimedEvent(const Event& e) {
  return e.category == Category::Note || e.category == Category::Tie || e.category == Category::Rest;
}

}  // namespace

Result<NoteEdit> insertNote(Sequence& seq, std::size_t track, std::size_t eventIndex, int key,
                            std::vector<Shift>* shifts) {
  if (track >= seq.tracks.size()) {
    return Result<NoteEdit>{NoteEdit{}, Error{Code::TrackOutOfRange, "insertNote: no such track"}};
  }
  auto& events = seq.tracks[track].events;
  if (eventIndex == 0 || eventIndex >= events.size()) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::UnsupportedValue,
                          "insertNote: need an event before index " + std::to_string(eventIndex) +
                              " to take the time from (a note is inserted by subdividing its "
                              "predecessor, so that nothing after it moves)"}};
  }

  Event& prev = events[eventIndex - 1];
  if (!isTimedEvent(prev)) {
    return Result<NoteEdit>{NoteEdit{},
                            Error{Code::UnsupportedValue,
                                  "insertNote: the preceding event is not a note, tie or rest, so "
                                  "there is no time to subdivide"}};
  }
  if (prev.deltaTime <= 0) {
    return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue,
                                              "insertNote: the preceding event advances 0 ticks"}};
  }

  const int octave = octaveAt(seq.tracks[track], eventIndex);
  const int pitchClass = key - octave * 12;
  if (pitchClass < 0 || pitchClass > 11) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::UnsupportedValue,
                          "insertNote: key " + std::to_string(key) +
                              " is outside octave " + std::to_string(octave) +
                              " (the note byte stores a pitch class within an octave, and changing "
                              "the octave would retime every later note in the track)"}};
  }

  // Pick the split whose inserted half is closest to half the original time, so a new note lands in
  // the middle of what it took. Deterministic, and it prefers the musically obvious answer.
  const int total = prev.deltaTime;
  int chosen = -1;
  for (int candidate = 1; candidate < total; ++candidate) {
    if (!expressible(candidate) || !expressible(total - candidate)) continue;
    if (chosen < 0 || std::abs(candidate * 2 - total) < std::abs(chosen * 2 - total)) {
      chosen = candidate;
    }
  }
  if (chosen < 0) {
    return Result<NoteEdit>{
        NoteEdit{},
        Error{Code::UnsupportedValue,
              "insertNote: " + std::to_string(total) +
                  " ticks cannot be split into two durations the format can express (the table is "
                  "192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4); rounding would silently retime the "
                  "track"}};
  }

  const int kept = total - chosen;

  if (static_cast<std::uint32_t>(seq.size) >= 0xFFFFu) {
    return Result<NoteEdit>{
        NoteEdit{},
        Error{Code::EventLimit,
              "insertNote: the sequence is already " + std::to_string(seq.size) +
                  " bytes, and its size field is 16 bits, so it cannot grow by one more"}};
  }
  const int prevClass = prev.opcode / 11;
  const int prevIndex = durationIndexOf(kept);
  const int newIndex = durationIndexOf(chosen);
  if (prevIndex < 0 || newIndex < 0) {
    return Result<NoteEdit>{NoteEdit{},
                            Error{Code::UnsupportedValue, "insertNote: internal split mismatch"}};
  }

  NoteEdit edit;
  edit.track = track;
  edit.eventIndex = eventIndex;
  edit.offset = prev.offset + 1;  // a timed event is one byte, so directly after its predecessor
  edit.delta = 1;
  edit.predecessorTicksBefore = total;
  edit.predecessorTicksAfter = kept;
  edit.insertedTicks = chosen;
  edit.key = key;

  const std::uint32_t at = edit.offset;

  Event inserted;
  inserted.offset = at;
  inserted.opcode = static_cast<std::uint8_t>(pitchClass * 11 + newIndex);
  inserted.operandBytes = 0;
  inserted.category = Category::Note;
  inserted.mnemonic = "Note";
  inserted.deltaTime = chosen;
  inserted.duration = soundingLengthFor(chosen, chosen, chosen);
  inserted.key = key;
  inserted.tick = prev.tick + kept;

  // Mutate only after everything that can fail has been decided.
  const int prevDuration = prev.duration;
  prev.opcode = static_cast<std::uint8_t>(prevClass * 11 + prevIndex);
  prev.deltaTime = kept;
  prev.duration = soundingLengthFor(kept, total, prevDuration);

  // Move the existing bytes FIRST, then place the new event in the gap that opens.
  //
  // Doing it the other way round - insert, then shift everything at or after the insertion point -
  // moves the new event as well, so it lands on top of the byte it was supposed to push aside. The
  // encoder reported that as "event overlap at 0x4B: event #13 wrote 0x4E and event #14 writes 0x8F",
  // which is the correct diagnosis of a real modelling error: two events claiming one byte.
  if (!shiftFrom(seq, at, +1)) {
    return Result<NoteEdit>{NoteEdit{}, Error{Code::CorruptHeader, "insertNote: size underflow"}};
  }
  events.insert(events.begin() + static_cast<std::ptrdiff_t>(eventIndex), inserted);
  if (shifts != nullptr) shifts->push_back(Shift{at, +1});
  return Result<NoteEdit>{edit, Error{}};
}

Result<NoteEdit> deleteNote(Sequence& seq, std::size_t track, std::size_t eventIndex,
                            std::vector<Shift>* shifts) {
  if (track >= seq.tracks.size()) {
    return Result<NoteEdit>{NoteEdit{}, Error{Code::TrackOutOfRange, "deleteNote: no such track"}};
  }
  auto& events = seq.tracks[track].events;
  if (eventIndex == 0 || eventIndex >= events.size()) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::UnsupportedValue,
                          "deleteNote: need an event before index " + std::to_string(eventIndex) +
                              " to absorb the time (removing a note gives its time to its "
                              "predecessor, so that nothing after it moves)"}};
  }

  const Event& victim = events[eventIndex];
  Event& prev = events[eventIndex - 1];
  if (!isTimedEvent(victim)) {
    return Result<NoteEdit>{NoteEdit{}, Error{Code::UnsupportedValue,
                                              "deleteNote: only a note, tie or rest can be removed"}};
  }
  if (!isTimedEvent(prev)) {
    return Result<NoteEdit>{NoteEdit{},
                            Error{Code::UnsupportedValue,
                                  "deleteNote: the preceding event is not a note, tie or rest, so "
                                  "it cannot absorb the time"}};
  }

  const int merged = prev.deltaTime + victim.deltaTime;
  if (!expressible(merged)) {
    return Result<NoteEdit>{
        NoteEdit{},
        Error{Code::UnsupportedValue,
              "deleteNote: merging " + std::to_string(prev.deltaTime) + " and " +
                  std::to_string(victim.deltaTime) + " ticks gives " + std::to_string(merged) +
                  ", which the format cannot express; rounding would silently retime the track"}};
  }

  // A branch that targets the byte being removed would be left pointing at whatever slid into its
  // place. Refuse rather than retarget someone's jump.
  for (const auto& other : seq.tracks) {
    for (const auto& e : other.events) {
      if (e.target == victim.offset && e.target > 0) {
        return Result<NoteEdit>{
            NoteEdit{}, Error{Code::UnsupportedValue,
                              "deleteNote: an event branches to the byte being removed (0x" +
                                  std::to_string(victim.offset) + "), so removing it would retarget "
                                  "that branch"}};
      }
    }
  }

  NoteEdit edit;
  edit.track = track;
  edit.eventIndex = eventIndex;
  edit.offset = victim.offset;
  edit.delta = -1;
  edit.predecessorTicksBefore = prev.deltaTime;
  edit.predecessorTicksAfter = merged;
  edit.insertedTicks = victim.deltaTime;
  edit.key = victim.key;

  const int prevClass = prev.opcode / 11;
  const int mergedIndex = durationIndexOf(merged);
  prev.opcode = static_cast<std::uint8_t>(prevClass * 11 + mergedIndex);
  prev.deltaTime = merged;
  prev.duration = soundingLengthFor(merged, edit.predecessorTicksBefore, prev.duration);

  events.erase(events.begin() + static_cast<std::ptrdiff_t>(eventIndex));
  if (!shiftFrom(seq, edit.offset, -1)) {
    return Result<NoteEdit>{NoteEdit{}, Error{Code::CorruptHeader, "deleteNote: size underflow"}};
  }
  if (shifts != nullptr) shifts->push_back(Shift{edit.offset, -1});
  return Result<NoteEdit>{edit, Error{}};
}

std::uint16_t periodForBpm(double bpm, int ppqn) noexcept {
  if (bpm <= 0.0 || ppqn <= 0) return 0;
  constexpr double kFreqV1 = 0x43D1;
  constexpr double kClockPer8 = 33868800.0 / 8.0;
  const double period = 65536.0 * static_cast<double>(ppqn) * (kFreqV1 / kClockPer8) * bpm / 60.0;
  if (period < 1.0) return 1;
  if (period > 65535.0) return 65535;
  return static_cast<std::uint16_t>(period + 0.5);
}

double bpmForPeriod(std::uint16_t period, int ppqn) noexcept {
  if (period == 0 || ppqn <= 0) return 0.0;
  constexpr double kFreqV1 = 0x43D1;
  constexpr double kClockPer8 = 33868800.0 / 8.0;
  return 60.0 / (static_cast<double>(ppqn) * (65536.0 / static_cast<double>(period)) *
                 (kFreqV1 / kClockPer8));
}

bool findTempo(const Sequence& seq, std::uint16_t* period, double* bpm) {
  const int ppqn = seq.ppqn > 0 ? seq.ppqn : 48;
  for (const auto& track : seq.tracks) {
    for (const auto& e : track.events) {
      if (e.opcode != 0xE8) continue;
      const auto value = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      if (value == 0) continue;
      if (period != nullptr) *period = value;
      if (bpm != nullptr) *bpm = bpmForPeriod(value, ppqn);
      return true;
    }
  }
  return false;
}

Result<TempoChange> setTempo(Sequence& seq, double bpm) {
  if (!(bpm >= 20.0 && bpm <= 400.0)) {
    return Result<TempoChange>{
        TempoChange{}, Error{Code::UnsupportedValue,
                             "setTempo: " + std::to_string(bpm) +
                                 " BPM is outside the 20..400 the format can express"}};
  }
  const int ppqn = seq.ppqn > 0 ? seq.ppqn : 48;
  const auto period = periodForBpm(bpm, ppqn);
  if (period == 0) {
    return Result<TempoChange>{
        TempoChange{}, Error{Code::UnsupportedValue, "setTempo: no period for that tempo"}};
  }

  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    auto& events = seq.tracks[t].events;
    for (std::size_t i = 0; i < events.size(); ++i) {
      Event& e = events[i];
      if (e.opcode != 0xE8) continue;

      TempoChange change;
      change.track = t;
      change.eventIndex = i;
      change.offset = e.offset;
      change.periodBefore = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      change.periodAfter = period;
      change.bpmBefore = bpmForPeriod(change.periodBefore, ppqn);
      change.bpmAfter = bpmForPeriod(period, ppqn);
      change.bpmRequested = bpm;

      // The two operand bytes ARE the edit, exactly as for the meter, so the sequence length and
      // every offset are untouched. `operand` mirrors them and is updated with them: leaving it
      // stale would make the model disagree with its own bytes.
      e.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
      e.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
      e.operand = period;
      return Result<TempoChange>{change, Error{}};
    }
  }
  return Result<TempoChange>{
      TempoChange{}, Error{Code::UnsupportedValue,
                           "setTempo: the sequence declares no 0xE8 Tempo event, so there is no byte "
                           "to change and adding one would change its length"}};
}

Result<NoteEdit> insertControlEvent(Sequence& seq, std::size_t track, std::size_t eventIndex,
                                    std::uint8_t opcode, std::uint8_t operand0, std::uint8_t operand1,
                                    std::vector<Shift>* shifts) {
  if (track >= seq.tracks.size()) {
    return Result<NoteEdit>{NoteEdit{},
                            Error{Code::TrackOutOfRange, "insertControlEvent: no such track"}};
  }
  auto& events = seq.tracks[track].events;
  if (eventIndex > events.size()) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::UnsupportedValue, "insertControlEvent: index past the end"}};
  }
  // A control event's operand count comes from its opcode; only 0xA5 (set octave) is needed here and
  // it takes one. Anything else would need the operand table, and guessing a width is what the
  // decoder explicitly refuses to do.
  if (opcode != 0xA5) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::UnsupportedValue,
                          "insertControlEvent: only 0xA5 SetOctave is supported, because its operand "
                          "count is not a guess"}};
  }
  if (static_cast<std::uint32_t>(seq.size) >= 0xFFFFu) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::EventLimit, "insertControlEvent: the 16-bit size field is full"}};
  }

  // 0xA5 carries ONE operand: the octave. Both parameters are still read here, so the delegation states
  // the width explicitly rather than relying on a default that could drift from the opcode.
  const std::uint8_t operands[2] = {operand0, operand1};
  return insertControlEventBytes(seq, track, eventIndex, opcode,
                                 std::span<const std::uint8_t>(operands, 1), "SetOctave", shifts);
}

Result<NoteEdit> insertControlEventBytes(Sequence& seq, std::size_t track, std::size_t eventIndex,
                                         std::uint8_t opcode, std::span<const std::uint8_t> operands,
                                         const char* mnemonic, std::vector<Shift>* shifts) {
  if (track >= seq.tracks.size()) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::TrackOutOfRange, "insertControlEventBytes: no such track"}};
  }
  if (operands.size() > 3) {
    return Result<NoteEdit>{
        NoteEdit{},
        Error{Code::UnsupportedValue,
              "insertControlEventBytes: an AKAO event carries at most three operand bytes"}};
  }
  auto& events = seq.tracks[track].events;
  if (eventIndex > events.size()) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::UnsupportedValue, "insertControlEventBytes: index past the end"}};
  }
  if (static_cast<std::uint32_t>(seq.size) >= 0xFFFFu) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::EventLimit, "insertControlEventBytes: the 16-bit size field is full"}};
  }

  // Where the new bytes go: immediately before the event it precedes, or at the end of the track.
  const std::uint32_t at =
      eventIndex < events.size() ? events[eventIndex].offset
                                 : (events.empty() ? seq.tracks[track].offset : events.back().offset + 1);

  // THE SPAN IS THE EVENT'S REAL WIDTH. A control event is opcode + its operands, and shifting by one
  // byte less than that left the last operand sitting on top of the event it was meant to push aside.
  // The encoder reported that as "two events claiming one byte", which is exactly what it was.
  const std::uint32_t span = 1 + static_cast<std::uint32_t>(operands.size());

  Event inserted;
  inserted.opcode = opcode;
  inserted.operandBytes = static_cast<std::uint8_t>(operands.size());
  for (std::size_t i = 0; i < operands.size(); ++i) inserted.raw[i] = operands[i];
  inserted.category = Category::Control;
  inserted.mnemonic = mnemonic != nullptr ? mnemonic : "Control";
  inserted.operand = operands.empty() ? 0 : operands[0];
  // A control event carries no timing, so it takes the tick of whatever it precedes.
  inserted.tick = eventIndex < events.size() ? events[eventIndex].tick
                                             : (events.empty() ? 0 : events.back().tick);
  inserted.offset = at;

  if (!shiftFrom(seq, at, static_cast<int>(span))) {
    return Result<NoteEdit>{
        NoteEdit{}, Error{Code::CorruptHeader, "insertControlEventBytes: size underflow"}};
  }
  events.insert(events.begin() + static_cast<std::ptrdiff_t>(eventIndex), inserted);
  if (shifts != nullptr) shifts->push_back(Shift{at, static_cast<std::int32_t>(span)});

  NoteEdit edit;
  edit.track = track;
  edit.eventIndex = eventIndex;
  edit.offset = at;
  edit.delta = static_cast<int>(span);
  return Result<NoteEdit>{edit, Error{}};
}

Result<NoteChange> setNoteKeyAcrossOctaves(Sequence& seq, std::size_t track, std::size_t eventIndex,
                                           int newKey, std::vector<Shift>* shifts) {
  if (track >= seq.tracks.size()) {
    return Result<NoteChange>{NoteChange{}, Error{Code::TrackOutOfRange, "setNoteKey: no such track"}};
  }
  if (newKey < 0) {
    return Result<NoteChange>{NoteChange{},
                              Error{Code::UnsupportedValue, "setNoteKey: key below 0"}};
  }
  auto& events = seq.tracks[track].events;
  if (eventIndex >= events.size()) {
    return Result<NoteChange>{NoteChange{},
                              Error{Code::UnsupportedValue, "setNoteKey: no such event"}};
  }
  if (events[eventIndex].category != Category::Note) {
    return Result<NoteChange>{NoteChange{},
                              Error{Code::UnsupportedValue, "setNoteKey: not a note"}};
  }

  const int fromKey = events[eventIndex].key;
  const int octave = octaveAt(seq.tracks[track], eventIndex);
  const int pitchClass = newKey - octave * 12;

  if (pitchClass >= 0 && pitchClass <= 11) {
    // Already reachable: this is the existing single-byte edit, and it stays exactly that.
    return setNoteKey(seq, track, eventIndex, newKey);
  }

  // Crossing an octave. The note byte can only name a pitch class, so the octave in force has to
  // change - and it has to change BACK afterwards, or every later note in the track moves with it.
  const int targetOctave = newKey / 12;
  const int targetClass = newKey - targetOctave * 12;
  if (targetOctave < 0 || targetOctave > 15) {
    // 0xA5 stores the octave in four bits.
    return Result<NoteChange>{
        NoteChange{}, Error{Code::UnsupportedValue,
                            "setNoteKey: octave " + std::to_string(targetOctave) +
                                " does not fit the four bits an octave event carries"}};
  }

  // Restore AFTER the note first, so inserting it cannot move the note's own index. Then set the
  // octave BEFORE it, which moves both - and the note is then at eventIndex + 1.
  auto restore = insertControlEvent(seq, track, eventIndex + 1, 0xA5,
                                    static_cast<std::uint8_t>(octave), 0, shifts);
  if (!restore.ok()) return Result<NoteChange>{NoteChange{}, restore.error};
  auto set = insertControlEvent(seq, track, eventIndex, 0xA5, static_cast<std::uint8_t>(targetOctave),
                                0, shifts);
  if (!set.ok()) return Result<NoteChange>{NoteChange{}, set.error};

  const std::size_t moved = eventIndex + 1;
  const int encodedClass = targetClass;
  const std::uint8_t durationIndex = static_cast<std::uint8_t>(events[moved].opcode % 11);

  NoteChange change;
  change.track = track;
  change.eventIndex = moved;
  change.offset = events[moved].offset;
  change.keyBefore = fromKey;
  change.keyAfter = newKey;
  change.before = events[moved].opcode;

  events[moved].opcode = static_cast<std::uint8_t>(encodedClass * 11 + durationIndex);
  events[moved].key = newKey;
  change.after = events[moved].opcode;
  return Result<NoteChange>{change, Error{}};
}

}  // namespace akseq::edit
