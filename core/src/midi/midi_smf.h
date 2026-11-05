// Akao Sequencer — the SMF parser shared by analysis and conversion (docs/153 §153.2).
//
// WHY THIS HEADER EXISTS. The MIDI import is now two stages: `analyzeMidiFile` shows the user what the
// file contains and what each target driver can do with it, then `importMidiFile` converts with the chosen
// policies. Both stages must read the same parse, or the report the user approved and the conversion that
// runs could disagree. This is an INTERNAL header (core/src, not core/include): it types the parsed file,
// not a public API.
//
// WHAT IS CAPTURED AND WHY. The previous parser kept only what the old conversion needed — notes,
// controllers, programs, bends, tempo, the first track name. The analysis needs the metadata it used to
// skip: time signatures (the bar grid for repeat detection and the score), markers (loopStart/loopEnd and
// section names), SysEx presence (GM/GS/XG reset, master tune), and channel/polyphonic aftertouch, which
// the old code walked past without even counting.

#ifndef AKSEQ_MIDI_MIDI_SMF_H
#define AKSEQ_MIDI_MIDI_SMF_H

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::midi::detail {

enum class EvKind : std::uint8_t {
  NoteOn,
  NoteOff,
  Control,
  Program,
  Bend,
  ChannelPressure,
  PolyPressure,
};

struct RawEvent {
  std::int32_t tick = 0;
  EvKind kind = EvKind::NoteOn;
  std::uint8_t ch = 0;
  std::uint8_t a = 0;  // key / cc number / patch / bend LSB / pressure value
  std::uint8_t b = 0;  // velocity / cc value / bend MSB / poly-pressure value
  // WHICH MTrk THIS EVENT CAME FROM (0-based, in file order). A Format-1 file is a set of source
  // tracks, and a track is normally ONE instrument's part: several of them may share one MIDI channel
  // and alternate in time (the user's Cloud Smiles file has Flute Alt, Trumpet and Harp all on
  // channel 0). The channel's own state cannot say which part a note belongs to, but the source track
  // can - the converter resolves each part's Program Change inside its own track and keeps the part on
  // its own lane(s). Default 0 keeps every single-track caller honest.
  int sourceTrack = 0;
};

struct TempoChange {
  std::int32_t tick = 0;
  std::uint32_t usPerBeat = 500000;
};

// A time-signature meta event (0x58). `denominator` is the real denominator, already 2^dd.
struct MeterChange {
  std::int32_t tick = 0;
  int numerator = 4;
  int denominator = 4;
};

// A marker (0x06), cue (0x07), text (0x01) or lyric (0x05) meta event, in file order. The analysis uses
// markers for loop points and section names; text is kept because a track name is often the song name and
// because the loop conventions in the wild live in ordinary text events.
struct MidiMetaText {
  std::int32_t tick = 0;
  std::uint8_t type = 0x01;
  std::string text;
};

// A SysEx payload without its F0/F7 framing, for the reset/master-tune events the importer must understand
// rather than skip (ANALYSIS only in this round; conversion reads the same vector).
struct SysexEvent {
  std::int32_t tick = 0;
  std::vector<std::uint8_t> bytes;
};

// Is this payload a GM/GS/XG reset? The parser strips the F0/F7 framing, so this looks at the payload:
// GM F0 7E <dev> 09 01 F7; GS F0 41 <dev> 42 12 40 00 7F 00 41 F7; XG F0 43 <dev> 4C 00 00 7E 00 F7. The
// device byte is ignored (7F is "all devices"; a file may name a channel).
[[nodiscard]] inline bool isMidiResetSysex(const std::vector<std::uint8_t>& bytes) noexcept {
  if (bytes.size() >= 4 && bytes[0] == 0x7E && bytes[2] == 0x09 && bytes[3] == 0x01) return true;
  if (bytes.size() >= 10 && bytes[0] == 0x41 && bytes[3] == 0x42 && bytes[4] == 0x12 &&
      bytes[5] == 0x40 && bytes[6] == 0x00 && bytes[7] == 0x7F && bytes[8] == 0x00) {
    return true;
  }
  if (bytes.size() >= 8 && bytes[0] == 0x43 && bytes[3] == 0x4C && bytes[4] == 0x00 &&
      bytes[5] == 0x00 && bytes[6] == 0x7E) {
    return true;
  }
  return false;
}

struct ParsedFile {
  std::uint16_t format = 0;
  std::uint16_t division = 48;
  int declaredTracks = 0;
  int foundTracks = 0;

  std::vector<RawEvent> events;  // stable-sorted by tick (conversion order)
  std::vector<TempoChange> tempos;
  std::vector<MeterChange> meters;
  std::vector<MidiMetaText> texts;
  std::vector<SysexEvent> sysex;
  std::string songName;  // first track-name (0x03) meta event, empty when absent
  // EACH MTrk'S OWN NAME (0x03), indexed by `RawEvent::sourceTrack`. The names are the only human
  // label a multi-track file gives its parts ("Flute Alt", "Strings 3", "Piano"), and the patch
  // report names each source track by them instead of by a bare index.
  std::vector<std::string> trackNames;

  // Counts of the meta events the model has no direct representation for. The analysis reports these
  // rather than pretending they were carried.
  int smpteOffsetCount = 0;
  int keySignatureCount = 0;
  int sequencerSpecificCount = 0;
  int unknownMetaCount = 0;
};

// Read and parse a file. Returns false and fills `error` on any structural problem; a partial parse is
// never reported as success (docs/143 §2).
[[nodiscard]] bool loadAndParseMidiFile(const std::string& path, ParsedFile& out,
                                        std::string* error = nullptr);

}  // namespace akseq::midi::detail

#endif  // AKSEQ_MIDI_MIDI_SMF_H
