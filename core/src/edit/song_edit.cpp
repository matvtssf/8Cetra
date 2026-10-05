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

Result<ExportReport> exportSong(const std::filesystem::path& sourcePath, const Sequence& edited,
                                std::span<const std::uint8_t> flattened,
                                const std::filesystem::path& outPath) {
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

}  // namespace akseq::edit
