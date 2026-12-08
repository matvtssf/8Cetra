// Akao Sequencer — AKAO VERSION_1_0 sequence decoder.
//
// Provenance: the opcode mnemonics come from VGMTrans `Akao/AkaoSeq.cpp`,
// `AkaoSeq::LoadEventMap()` (the VERSION_1_0 branch); the operand widths come from
// `AkaoTrack::readEvent()`. VGMTrans is zlib-licensed. This is an independent implementation
// written against that understanding, not a copy of their code.
//
// Everything here is VERSION_1_0 (Final Fantasy 7). Other versions differ, sometimes
// substantially — see docs/02-formats-psf-akao.md 2.12.

#include "akseq/codec/akao/akao_seq.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace akseq::codec::akao {
namespace {

// Delta-time table, indexed by (note byte % 11).
// Source: VGMTrans `DELTA_TIME_TABLE`.
constexpr std::array<std::uint16_t, 11> kDeltaTimeTable{192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};

// The octave a drum kit's note bytes are fixed to. VGMTrans, `AkaoTrack::readEvent`: a drum note is
// `drum_octave * 12 + note / 11`, with `drum_octave = 2`, regardless of the octave register.
constexpr int kDrumOctave = 2;

struct OpInfo {
  const char* mnemonic;  // nullptr => VGMTrans maps this byte to EVENT_UNIMPLEMENTED
  Category category;
  std::uint8_t operands;  // operand bytes following the opcode byte
};

// Opcode table for VERSION_1_0, indexed by (opcode - 0xA0).
// Bytes 0x00..0x99 are notes/ties/rests and never reach this table.
//
// Note the null entries: 0xE0-0xE7, 0xFA-0xFC and 0xFF are EVENT_UNIMPLEMENTED in VGMTrans,
// which stops parsing the track there. We treat them as hard errors rather than skipping,
// because guessing an operand width would silently corrupt the rest of the walk.
constexpr std::array<OpInfo, 96> kOpTable{{
    /* 0xA0 */ {"End", Category::End, 0},
    /* 0xA1 */ {"ProgramChange", Category::Control, 1},
    /* 0xA2 */ {"NextNoteLength", Category::Control, 1},
    /* 0xA3 */ {"Volume", Category::Control, 1},
    /* 0xA4 */ {"PitchSlide", Category::Control, 2},
    /* 0xA5 */ {"Octave", Category::Control, 1},
    /* 0xA6 */ {"OctaveUp", Category::Control, 0},
    /* 0xA7 */ {"OctaveDown", Category::Control, 0},
    /* 0xA8 */ {"Expression", Category::Control, 1},
    /* 0xA9 */ {"ExpressionFade", Category::Control, 2},
    /* 0xAA */ {"Pan", Category::Control, 1},
    /* 0xAB */ {"PanFade", Category::Control, 2},
    /* 0xAC */ {"NoiseClock", Category::Control, 1},
    /* 0xAD */ {"AdsrAttackRate", Category::Control, 1},
    /* 0xAE */ {"AdsrDecayRate", Category::Control, 1},
    /* 0xAF */ {"AdsrSustainLevel", Category::Control, 1},
    /* 0xB0 */ {"AdsrDecaySustain", Category::Control, 2},
    /* 0xB1 */ {"AdsrSustainRate", Category::Control, 1},
    /* 0xB2 */ {"AdsrReleaseRate", Category::Control, 1},
    /* 0xB3 */ {"ResetAdsr", Category::Control, 0},
    /* 0xB4 */ {"Vibrato", Category::Control, 3},
    /* 0xB5 */ {"VibratoDepth", Category::Control, 1},
    /* 0xB6 */ {"VibratoOff", Category::Control, 0},
    /* 0xB7 */ {"AdsrAttackMode", Category::Control, 1},
    /* 0xB8 */ {"Tremolo", Category::Control, 3},
    /* 0xB9 */ {"TremoloDepth", Category::Control, 1},
    /* 0xBA */ {"TremoloOff", Category::Control, 0},
    /* 0xBB */ {"AdsrSustainMode", Category::Control, 1},
    /* 0xBC */ {"PanLfo", Category::Control, 2},
    /* 0xBD */ {"PanLfoDepth", Category::Control, 1},
    /* 0xBE */ {"PanLfoOff", Category::Control, 0},
    /* 0xBF */ {"AdsrReleaseMode", Category::Control, 1},
    /* 0xC0 */ {"Transpose", Category::Control, 1},
    /* 0xC1 */ {"TransposeRel", Category::Control, 1},
    /* 0xC2 */ {"ReverbOn", Category::Control, 0},
    /* 0xC3 */ {"ReverbOff", Category::Control, 0},
    /* 0xC4 */ {"NoiseOn", Category::Control, 0},
    /* 0xC5 */ {"NoiseOff", Category::Control, 0},
    /* 0xC6 */ {"PitchModOn", Category::Control, 0},
    /* 0xC7 */ {"PitchModOff", Category::Control, 0},
    /* 0xC8 */ {"LoopStart", Category::Loop, 0},
    /* 0xC9 */ {"LoopUntil", Category::Loop, 1},
    /* 0xCA */ {"LoopAgain", Category::Loop, 0},
    /* 0xCB */ {"ResetVoiceEffects", Category::Control, 0},
    /* 0xCC */ {"SlurOn", Category::Control, 0},
    /* 0xCD */ {"SlurOff", Category::Control, 0},
    /* 0xCE */ {"NoiseOnDelay", Category::Control, 1},
    /* 0xCF */ {"NoiseDelayToggle", Category::Control, 1},
    /* 0xD0 */ {"LegatoOn", Category::Control, 0},
    /* 0xD1 */ {"LegatoOff", Category::Control, 0},
    /* 0xD2 */ {"PitchModOnDelay", Category::Control, 1},
    /* 0xD3 */ {"PitchModDelayToggle", Category::Control, 1},
    /* 0xD4 */ {"PitchSideChainOn", Category::Control, 0},
    /* 0xD5 */ {"PitchSideChainOff", Category::Control, 0},
    /* 0xD6 */ {"PitchToVolumeOn", Category::Control, 0},
    /* 0xD7 */ {"PitchToVolumeOff", Category::Control, 0},
    /* 0xD8 */ {"Tuning", Category::Control, 1},
    /* 0xD9 */ {"TuningRel", Category::Control, 1},
    /* 0xDA */ {"PortamentoOn", Category::Control, 1},
    /* 0xDB */ {"PortamentoOff", Category::Control, 0},
    /* 0xDC */ {"FixedDuration", Category::Control, 1},
    /* 0xDD */ {"VibratoDepthFade", Category::Control, 2},
    /* 0xDE */ {"TremoloDepthFade", Category::Control, 2},
    /* 0xDF */ {"PanLfoFade", Category::Control, 2},
    /* 0xE0 */ {nullptr, Category::Unknown, 0},
    /* 0xE1 */ {nullptr, Category::Unknown, 0},
    /* 0xE2 */ {nullptr, Category::Unknown, 0},
    /* 0xE3 */ {nullptr, Category::Unknown, 0},
    /* 0xE4 */ {nullptr, Category::Unknown, 0},
    /* 0xE5 */ {nullptr, Category::Unknown, 0},
    /* 0xE6 */ {nullptr, Category::Unknown, 0},
    /* 0xE7 */ {nullptr, Category::Unknown, 0},
    /* 0xE8 */ {"Tempo", Category::Tempo, 2},
    /* 0xE9 */ {"TempoFade", Category::Tempo, 3},
    /* 0xEA */ {"ReverbDepth", Category::Control, 2},
    /* 0xEB */ {"ReverbDepthFade", Category::Control, 3},
    /* 0xEC */ {"DrumOn", Category::Control, 2},
    /* 0xED */ {"DrumOff", Category::Control, 0},
    /* 0xEE */ {"Jump", Category::Jump, 2},
    /* 0xEF */ {"CpuConditionalJump", Category::Jump, 3},
    /* 0xF0 */ {"LoopBranch", Category::Loop, 3},
    /* 0xF1 */ {"LoopBreak", Category::Loop, 3},
    /* 0xF2 */ {"ProgramChangeNoAttack", Category::Control, 1},
    /* 0xF3 */ {"F3", Category::Unknown, 0},
    /* 0xF4 */ {"OverlayVoiceOn", Category::Control, 2},
    /* 0xF5 */ {"OverlayVoiceOff", Category::Control, 0},
    /* 0xF6 */ {"OverlayVolumeBalance", Category::Control, 1},
    /* 0xF7 */ {"OverlayVolumeBalanceFade", Category::Control, 2},
    /* 0xF8 */ {"AlternateVoiceOn", Category::Control, 1},
    /* 0xF9 */ {"AlternateVoiceOff", Category::Control, 0},
    /* 0xFA */ {nullptr, Category::Unknown, 0},
    /* 0xFB */ {nullptr, Category::Unknown, 0},
    /* 0xFC */ {nullptr, Category::Unknown, 0},
    /* 0xFD */ {"TimeSignature", Category::Meter, 2},
    /* 0xFE */ {"Measure", Category::Meter, 2},
    /* 0xFF */ {nullptr, Category::Unknown, 0},
}};



std::uint16_t readLe16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

std::uint32_t readLe32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

std::string hexByte(std::uint8_t v) {
  char buf[8];
  std::snprintf(buf, sizeof(buf), "%02X", v);
  return buf;
}

template <class T>
Result<T> fail(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> r{};
  r.error = Error{code, std::move(detail), offset};
  return r;
}

// Trace one track. Termination is the correctness signal: the walk must finish at EVENT_END, or
// come back to an address it has already decoded (which is what an infinite song loop is).
Result<Track> decodeTrack(std::span<const std::uint8_t> seq, std::uint32_t start,
                          std::size_t trackNumber) {
  Track track;
  track.offset = start;
  const std::size_t len = seq.size();

  if (start >= len) {
    return fail<Track>(Code::TrackOutOfRange,
                       "track " + std::to_string(trackNumber) + " starts at " + std::to_string(start) +
                           ", past the sequence end (" + std::to_string(len) + ")",
                       start);
  }

  std::vector<bool> visited(len, false);
  std::uint32_t cur = start;
  std::int32_t tick = 0;
  int octave = 0;
  bool sawOctave = false;
  bool slur = false;
  bool legato = false;
  // 0xEC DrumOn / 0xED DrumOff, sticky per track like every other driver register. It changes how a
  // note byte becomes a key - see the drum rule at the note site below.
  bool drum = false;
  std::uint8_t lastDeltaTime = 0;
  std::uint8_t oneTimeDeltaTime = 0;
  std::uint8_t deltaTimeOverwrite = 0;
  bool useOneTime = false;
  std::array<std::uint32_t, 4> loopBegin{};
  std::array<std::uint16_t, 4> loopCounter{};
  int loopLayer = 0;
  int loopDepth = 0;  // audit 06 L-06: closes/opens are paired; a closer with no opener is an error

  for (;;) {
    if (track.events.size() >= kMaxEventsPerTrack) {
      return fail<Track>(Code::EventLimit,
                         "track " + std::to_string(trackNumber) + " exceeded " +
                             std::to_string(kMaxEventsPerTrack) + " events without terminating",
                         cur);
    }
    if (cur >= len) {
      return fail<Track>(Code::TrackOutOfRange,
                         "track " + std::to_string(trackNumber) + " ran past the sequence end at " +
                             std::to_string(cur),
                         cur);
    }
    if (visited[cur]) {
      track.loops = true;
      track.loopPoint = cur;
      break;
    }
    visited[cur] = true;

    const std::uint8_t op = seq[cur];

    // --- notes, ties and rests: bytes 0x00..0x99 ----------------------------
    if (op <= 0x99) {
      // THE TIE BOUNDARY, AND WHY IT IS 0x84 AND NOT VGMTrans' 0x83.
      //
      // The range is 0x00..0x99 = 154 bytes and the encoding is `pitchClass * 11 + lengthIndex`, so
      // fourteen classes of eleven lengths divide it exactly with nothing left over: classes 0..11
      // are the twelve notes (their last byte is 11*11+10 = 0x83), 12 is the tie (0x84..0x8E) and 13
      // is the rest (0x8F..0x99). `op >= 0x83` therefore takes the last byte of pitch class 11 away
      // from `b` and gives the tie twelve lengths instead of eleven.
      //
      // VGMTrans `AkaoTrack::readEvent` says `op_tie = note_byte >= 0x83`, and this was a faithful
      // port of it. Three independent things say that threshold is one byte loose:
      //
      //   1. THE ARITHMETIC. `note_byte / 11` is only ever computed for a note, so VGMTrans never
      //      contradicts itself in code — but 0x83 = 11*11+10 is pitch class 11 by construction.
      //   2. THE CENSUS over the 90 FF7 songs, all 245,107 note-range events (scratch/note_bytes.txt
      //      and scratch/note_bytes_full.txt, from `psfinfo --disasm <file> 1000000`). Index 10 (the
      //      4-tick length) occurs for EVERY pitch class 0..11 — counts 429 114 17 15 6 15 5 21 3 22
      //      42 19 — so VGMTrans' reading makes pitch class 11 the only one of the twelve with no
      //      index-10 event at all, while 0x83's own count of 19 sits between its neighbours' 22
      //      and 42. The tie's index 10 (0x8E) is 7 and the rest's (0x99) is 82.
      //
      //      THAT NUMBER WAS 3 IN THE FIRST MEASUREMENT, and the difference is worth recording:
      //      `psfinfo --disasm <file>` with no count argument stops after about 1150 events, so the
      //      first census silently missed 94% of 417 World Crisis — which is exactly how it came to
      //      report that only two songs contained a 0x83. Handover method rule 1, earned again: a
      //      tool that does not show something is not evidence that the thing is missing. The digest
      //      tool did not have the cap, which is how the third song was found.
      //   3. THE MUSIC, which is the deciding one. Where 0x83 appears in the visible detail it is a
      //      step of a chromatic scale, and the tie reading deletes that step:
      //        115  +0x72 key 61   +0x73 key 60   +0x74 OctaveDown   +0x75 op 83   +0x77 key 58
      //             i.e. C#5 C5 [octave down] B4 A#4 — the B4 is 0x83
      //        402  0x78 key 70 (A#5)   op 83   OctaveUp   key 72 (C6)   key 73 (C#6)
      //             i.e. A#5 B5 C6 C#6 — the B5 is 0x83
      //      As a tie, 0x83 would instead extend the PREVIOUS note and delete that chromatic step.
      //
      // The byte stream is unchanged either way — one byte is consumed in both readings — so this is
      // a classification fix, not a walk change, and `tools/vgmref/vgmcompare.py` is unaffected by
      // construction: its comparison keys on the opcode BYTE, the tick, and note dur/delta (see
      // `note_value_mismatch`), all of which are identical for a tie and a note of the same length.
      // The observable effects are the piano roll's tie drawing, `edit::slur_spans`, the Player's
      // Tie note-off branch, and the decode digest for the three songs that contain a 0x83
      // (tests/decode-digest.txt, regenerated: 115 Oppressed People, 402 Weapon Raid and
      // 417 World Crisis).
      const bool isRest = op >= 0x8F;
      const bool isTie = !isRest && op >= 0x84;
      const std::uint16_t deltaFromOp = kDeltaTimeTable[op % 11];

      std::uint8_t delta = 0;
      if (useOneTime) {
        delta = oneTimeDeltaTime;
        useOneTime = false;
      }
      if (deltaTimeOverwrite != 0) delta = deltaTimeOverwrite;
      if (delta == 0) delta = static_cast<std::uint8_t>(deltaFromOp);

      std::uint8_t duration = delta;
      if (!slur && !legato) duration = static_cast<std::uint8_t>(std::max<int>(duration - 2, 0));
      lastDeltaTime = delta;

      Event e;
      e.offset = cur;
      e.opcode = op;
      e.operandBytes = 0;
      e.tick = tick;
      e.deltaTime = delta;

      if (isRest) {
        e.category = Category::Rest;
        e.mnemonic = "Rest";
      } else if (isTie) {
        e.category = Category::Tie;
        e.mnemonic = "Tie";
        e.duration = duration;
      } else {
        e.category = Category::Note;
        e.mnemonic = "Note";
        e.duration = duration;
        // THE DRUM RULE. On a drum track the note byte does NOT select a pitch by octave: a drum kit
        // ignores the octave register and maps the twelve relative keys onto its twelve records, so the
        // key is `24 + note/11` - fixed octave 2 - whatever 0xA5/0xA6/0xA7 last said. Provenance:
        // VGMTrans `AkaoTrack::readEvent`, `if (version <= VERSION_2) key = drum ? 24 + rel : octave*12 + rel`.
        //
        // This was unconditional `octave * 12 + note / 11`, which put every drum note one or two octaves
        // out whenever the track had set an octave: measured against the reference, 23 of the 90 files
        // diverged and EVERY divergence was a drum note, off by a whole 12 or 24. Playback survived it by
        // accident - the player reads `key % 12` for its drum records - but the piano roll, the editor
        // and any MIDI export took the key as absolute and displayed and edited the wrong pitch.
        e.key = drum ? kDrumOctave * 12 + (op / 11) : octave * 12 + (op / 11);
        if (!sawOctave) ++track.notesBeforeOctave;
      }

      tick += delta;
      track.events.push_back(e);
      ++cur;
      continue;
    }

    if (op <= 0x9F) {
      return fail<Track>(Code::UndefinedOpcode,
                         "track " + std::to_string(trackNumber) + ": byte 0x" + hexByte(op) +
                             " is in the range the format leaves undefined (0x9A-0x9F)",
                         cur);
    }

    const OpInfo& info = kOpTable[op - 0xA0];
    if (info.mnemonic == nullptr) {
      return fail<Track>(Code::UnknownOpcode,
                         "track " + std::to_string(trackNumber) + ": opcode 0x" + hexByte(op) +
                             " has no established meaning (VGMTrans maps it to EVENT_UNIMPLEMENTED)",
                         cur);
    }

    const std::uint32_t operandsAt = cur + 1;
    if (static_cast<std::size_t>(operandsAt) + info.operands > len) {
      return fail<Track>(Code::TrackOutOfRange,
                         "track " + std::to_string(trackNumber) + ": operands of 0x" + hexByte(op) +
                             " run past the sequence end",
                         cur);
    }
    const std::uint32_t after = operandsAt + info.operands;

    Event e;
    e.offset = cur;
    e.opcode = op;
    e.operandBytes = info.operands;
    e.category = info.category;
    e.mnemonic = info.mnemonic;
    e.tick = tick;

    const std::uint8_t* at = seq.data() + operandsAt;
    for (std::uint8_t i = 0; i < info.operands; ++i) e.raw[i] = at[i];

    if (info.operands == 1) {
      e.operand = at[0];
      e.signedOperand = static_cast<std::int8_t>(at[0]);
    } else if (info.operands == 2) {
      const std::uint16_t v = readLe16(at);
      e.operand = v;
      e.signedOperand = static_cast<std::int16_t>(v);
    } else if (info.operands == 3) {
      // A leading single-byte field (count or value) followed by a 16-bit relative offset.
      e.operand = at[0];
      e.signedOperand = static_cast<std::int16_t>(readLe16(at + 1));
    }

    cur = after;

    switch (op) {
      case 0xA5: octave = e.operand & 0x0F; sawOctave = true; break;
      case 0xA6: octave = (octave + 1) & 0x0F; sawOctave = true; break;
      case 0xA7: octave = (octave - 1) & 0x0F; sawOctave = true; break;

      case 0xA2:
        oneTimeDeltaTime = static_cast<std::uint8_t>(e.operand);
        lastDeltaTime = oneTimeDeltaTime;
        useOneTime = true;
        break;

      case 0xDC:
        deltaTimeOverwrite = static_cast<std::uint8_t>(
            std::clamp(static_cast<int>(lastDeltaTime) + e.signedOperand, 1, 255));
        break;

      case 0xC8: {
        // AUDIT 06 L-06: the LAYER counter is still the format's four-deep ring (the driver has no fifth
        // layer), but a fifth nested LoopStart is tolerated rather than rejected: real and generated
        // sequences in this corpus contain deeper brackets than the driver documentation implies, and
        // failing them turned 24 songs "absent" from the decode digest. The unsafe case fixed here is the
        // PAIRED-COUNT: `loopDepth` lets LoopAgain/LoopUntil know there is no opener to jump to (0xCA).
        ++loopDepth;
        loopLayer = (loopLayer + 1) & 3;
        loopBegin[loopLayer] = cur;
        loopCounter[loopLayer] = 0;
        break;
      }

      case 0xC9: {
        // NOTE (audit 06 L-06): only the LoopAgain case is treated as malformed. Real generated
        // sequences -- the NES import's exported AKAO among them -- DO contain a LoopUntil with no
        // LoopStart (the import writes a count-1 bracket whose opener was consumed), and the decoder has
        // always tolerated that; making it an error broke gate_m2/gate_g2/nes_volume. The unsafe part of
        // the old code was the LoopAgain jump to `loopBegin[0] == 0`, which is 0xCA's case below.
        const std::uint16_t count =
            e.operand == 0 ? 256 : static_cast<std::uint16_t>(e.operand);
        ++loopCounter[loopLayer];
        // A COUNTED LOOP IS A LOOP WHATEVER ITS COUNT, INCLUDING ONE PASS.
        //
        // The flag and the byte range used to be set only on the "repeat again" path (`counter < count`),
        // so a `0xC9 1` -- a bracket that opens and closes a phrase the model already contains once --
        // was invisible to everything that asks "does this track loop": the Player's loop-range search,
        // `akao_track`'s `loops`/`loop_point`, the editor's loop regions. An FF5 counted loop is emitted
        // with count 1 for exactly that form (its passes are already unrolled in the model), so the flag
        // has to describe the bracket, not the repeat count.
        track.loops = true;
        if (track.loopPoint == 0) {
          track.loopPoint = static_cast<std::int32_t>(loopBegin[loopLayer]);
        }
        // Record where the loop CLOSES as well as where it starts. Without the end there is no
        // loop range, only a point, and playback cannot know when to jump back.
        track.loopEnd = e.offset;
        if (loopCounter[loopLayer] >= count) {
          if (loopDepth > 0) --loopDepth;
          loopLayer = (loopLayer - 1) & 3;
        } else {
          // A counted loop repeats its body, but the MODEL records each byte exactly once.
          //
          // This used to set cur = loopBegin and let the `visited` guard end the track, on the
          // reading that "control returned to an address we have seen, so the track has looped".
          // That is wrong for a counted loop: the walk stopped dead at the LoopUntil and never
          // decoded anything after it. Where the loop body is only part of a track - which is how
          // FF7 writes a repeated phrase - the code after the LoopUntil IS the rest of the music.
          //
          // The damage was large and it is what "the strings cut out" sounds like: 11 of
          // One-Winged Angel's 16 tracks stopped after ~30 bytes, leaving 72% of that sequence
          // undecoded, and 110 Fighting, 109 Shinra Corporation and 408 Hurry, Faster! were all
          // under 30%. Those absent parts were not mis-played samples; they were never read.
          //
          // Not unrolled, deliberately. Iterating here would re-emit the body's events with the
          // same offsets, and the encoder requires a track's event offsets to strictly increase -
          // gate G2 caught exactly that. An editor needs each byte to appear once too. The repeat
          // is a PLAYBACK fact, so it is recorded as such: the walk falls through to the code after
          // the LoopUntil and the back-edge is remembered in track.loops / track.loopPoint.
        }
        break;
      }

      case 0xCA:
        if (loopDepth == 0) {
          return fail<Track>(Code::CorruptHeader,
                             "track " + std::to_string(trackNumber) + ": LoopAgain without a LoopStart",
                             cur);
        }
        ++loopCounter[loopLayer];
        cur = loopBegin[loopLayer];  // returns to a visited address: the walk stops there
        break;

      case 0xCC: slur = true; break;
      case 0xCD: slur = false; break;
      case 0xD0: legato = true; break;
      case 0xD1: legato = false; break;

      case 0xEC: drum = true; break;   // DrumOn: the kit's keys ignore the octave register
      case 0xED: drum = false; break;  // DrumOff: back to pitched notes

      case 0xEE:  // unconditional: always taken
        e.target = static_cast<std::uint32_t>(static_cast<std::int64_t>(after) + e.signedOperand);
        cur = e.target;
        break;

      case 0xEF:  // CPU-conditional: not taken on this pass; destination recorded
        e.target = static_cast<std::uint32_t>(static_cast<std::int64_t>(after) + e.signedOperand);
        break;
      // 0xF0 LoopBranch AND 0xF1 LoopBreak ARE NOT 0xEF, and grouping them here was wrong.
      //
      // VGMTrans' AkaoSeq.cpp - the reference this project already cites for the tempo formula - has:
      //
      //   case EVENT_LOOP_BRANCH: {
      //     const u16 count = raw_count == 0 ? 256 : raw_count;
      //     if (loop_counter[loop_layer] + 1 == count)
      //       curOffset = dest;      // TAKE THE BRANCH ON THE LAST PASS
      //     break;                   // otherwise FALL THROUGH
      //   }
      //
      // So 0xF0 is an EARLY LOOP EXIT: the code between the branch and its destination runs on every
      // pass BUT the last, and the destination is where the song continues. Treating it as "not taken"
      // decodes the last-pass-only tail as if it always ran and NEVER DECODES THE CONTINUATION AT ALL.
      //
      // That is the current best explanation for the user's report - "there are still songs that are
      // desyncing and breaking like crazy" - and the census points the same way: 0xF0 appears in
      // 110 Fighting (3 times) and 120 Still More Fighting (4 times), the two songs the user named, and
      // in 102a. Both implementations agree on the operand layout (a count byte then a signed 16-bit
      // offset, destination measured from the end of the instruction).
      //
      // NOT YET FIXED. The correct place is the unrolling in the player, which is the only code that
      // knows which PASS it is on, and therefore whether the branch is taken. Recorded here so the next
      // reader does not have to find it twice.
      case 0xF0:  // loop branch: taken on the LAST pass of the enclosing 0xC8 loop
      case 0xF1:  // loop break: conditional
        e.target = static_cast<std::uint32_t>(static_cast<std::int64_t>(after) + e.signedOperand);
        break;

      default:
        break;
    }

    if ((e.category == Category::Jump || e.category == Category::Loop) &&
        e.target >= len) {
      return fail<Track>(Code::TrackOutOfRange,
                         "track " + std::to_string(trackNumber) + ": branch from 0x" + hexByte(op) +
                             " targets " + std::to_string(e.target) + ", past the sequence end",
                         cur);
    }

    const bool isEnd = (op == 0xA0);
    track.events.push_back(e);
    if (isEnd) {
      track.reachedEnd = true;
      break;
    }
  }

  track.endTick = tick;
  return Result<Track>{std::move(track), Error{}};
}

}  // namespace

// THE PUBLIC VIEW OF THE TABLE ABOVE, and it is OUTSIDE the anonymous namespace on purpose: the first
// version sat inside it and got INTERNAL LINKAGE, so the test that exists to consult this table could not
// link against it. The namespace closes a few lines up; public functions live here, beside
// `measureCoverage` and `categoryName`.
OpcodeInfo opcodeInfo(std::uint8_t opcode) noexcept {
  OpcodeInfo out;
  if (opcode < 0xA0) return out;  // a note/tie/rest: not in this table
  const std::size_t index = static_cast<std::size_t>(opcode - 0xA0);
  if (index >= kOpTable.size()) return out;
  const OpInfo& info = kOpTable[index];
  if (info.mnemonic == nullptr) return out;  // EVENT_UNIMPLEMENTED: the walk stops here
  out.known = true;
  out.operands = info.operands;
  out.mnemonic = info.mnemonic;
  return out;
}

CoverageReport measureCoverage(std::span<const std::uint8_t> image, const Sequence& seq) {
  CoverageReport report;
  report.length = seq.length;
  if (seq.offset >= image.size() || seq.length == 0) return report;

  const std::size_t available = std::min<std::size_t>(seq.length, image.size() - seq.offset);
  const std::uint8_t* base = image.data() + seq.offset;

  // What the decoded model claims: each event's opcode byte plus its operand bytes.
  std::vector<bool> traced(available, false);
  std::size_t eventFirst = available;
  for (const Track& track : seq.tracks) {
    for (const Event& e : track.events) {
      if (e.offset < eventFirst) eventFirst = e.offset;
      const std::size_t width = 1u + e.operandBytes;
      for (std::size_t i = 0; i < width && e.offset + i < available; ++i) {
        traced[e.offset + i] = true;
      }
    }
  }
  for (std::size_t i = 0; i < available; ++i) {
    if (traced[i]) ++report.tracedBytes;
  }
  report.eventFirst = eventFirst;
  report.structuralBytes = eventFirst > kHeaderSize ? eventFirst - kHeaderSize : 0;

  // The full walk: from every track entry, follow BOTH arms of every conditional branch.
  //
  // `visited` tracks instruction starts so the walk terminates; `claimed` tracks byte ownership,
  // because an operand byte can also be a legitimate branch destination and must still be decoded
  // as an instruction when control reaches it.
  std::vector<bool> visited(available, false);
  std::vector<bool> claimed(available, false);
  std::vector<bool> queued(available, false);
  std::vector<std::uint32_t> worklist;
  for (const Track& track : seq.tracks) {
    if (track.offset < available && !queued[track.offset]) {
      queued[track.offset] = true;
      worklist.push_back(track.offset);
    }
  }

  constexpr std::size_t kStepBudget = 4000000;
  std::size_t steps = 0;

  while (!worklist.empty()) {
    const std::uint32_t cur = worklist.back();
    worklist.pop_back();
    if (cur >= available || visited[cur]) continue;
    visited[cur] = true;
    if (++steps > kStepBudget) {
      report.budgetExhausted = true;
      break;
    }

    const std::uint8_t op = base[cur];
    std::size_t width = 1;
    bool hasTarget = false;
    std::uint32_t target = 0;

    if (op > 0x99) {
      if (op <= 0x9F) {
        // The format leaves this range undefined, so the instruction width is unknowable and the
        // walk cannot continue past it.
        ++report.unknownReachable;
        if (report.firstUnknownOffset == 0) report.firstUnknownOffset = cur;
        claimed[cur] = true;
        continue;
      }
      const OpInfo& info = kOpTable[op - 0xA0];
      if (info.mnemonic == nullptr) {
        ++report.unknownReachable;
        if (report.firstUnknownOffset == 0) report.firstUnknownOffset = cur;
        claimed[cur] = true;
        continue;
      }
      width = 1u + info.operands;

      // The four branch opcodes carry a 16-bit relative offset in their trailing two bytes:
      // 0xEE alone (operands == 2), the conditional ones after a leading count byte (== 3).
      //
      // CORE-07: this read must not start unless the WHOLE event fits the window. This walk deliberately
      // visits destinations the decoder never walked, so a candidate can sit at the last byte and the
      // readLe16 below would run past the heap buffer; the claimed-byte loop beneath already guards with
      // `cur + i < available`, which is the evidence the tail can be short.
      if ((op == 0xEE || op == 0xEF || op == 0xF0 || op == 0xF1) && cur + width <= available) {
        if (info.operands == 2) {
          const std::int16_t rel = static_cast<std::int16_t>(readLe16(base + cur + 1));
          target = static_cast<std::uint32_t>(static_cast<std::int64_t>(cur) + width + rel);
          hasTarget = true;
        } else if (info.operands == 3) {
          const std::int16_t rel = static_cast<std::int16_t>(readLe16(base + cur + 2));
          target = static_cast<std::uint32_t>(static_cast<std::int64_t>(cur) + width + rel);
          hasTarget = true;
        }
      }
    }

    for (std::size_t i = 0; i < width && cur + i < available; ++i) claimed[cur + i] = true;

    const auto enqueue = [&](std::uint32_t at) {
      if (at < available && !queued[at]) {
        queued[at] = true;
        worklist.push_back(at);
      }
    };

    // 0xEE is unconditional. Every other opcode, including the conditional branches, falls
    // through as well — which is exactly the arm the single-path walk never explores.
    if (hasTarget) enqueue(target);
    if (op != 0xEE && op != 0xA0) enqueue(static_cast<std::uint32_t>(cur + width));
  }

  for (std::size_t i = 0; i < available; ++i) {
    if (claimed[i]) ++report.reachableBytes;
  }
  return report;
}

std::span<const std::uint16_t> deltaTimeTable() noexcept { return kDeltaTimeTable; }

std::int32_t writtenTicksOfNote(std::span<const Event> events, std::size_t noteEventIndex) noexcept {
  if (noteEventIndex >= events.size()) return 0;
  const Event& note = events[noteEventIndex];
  const std::int32_t start = std::max(note.tick, 0);
  // `deltaTime` IS THE WRITTEN SPAN, but `duration` is taken as a floor: a hand-built event (a test, or an
  // editor primitive) may set only the duration, and for every DECODED note `deltaTime >= duration` holds by
  // construction — `duration` is `deltaTime` or `deltaTime - 2` — so the floor changes nothing for real data
  // and keeps a synthetic event from collapsing to one tick.
  std::int32_t end = start + std::max(std::max(note.deltaTime, note.duration), 1);
  for (std::size_t i = noteEventIndex + 1; i < events.size(); ++i) {
    const Event& e = events[i];
    // A TIE CONTINUES THE NOTE, AND A CONTROL EVENT BETWEEN THE TWO DOES NOT BREAK IT.
    //
    // This used to `break` on the first non-Tie event, which silently understated every held note whose
    // run carried a parameter change. MEASURED on `318 You Can Hear the Cry of the Planet` track 8: a note
    // at tick 0 (dur 22) is followed by `0xA4 PitchSlide` at tick 24 and THEN its first tie, so the fold
    // stopped at the slide and the note measured 24 ticks instead of the ~550 its 22 ties span. The same
    // shape is FF5's documented hold — `note, $D6 pitch slide, tie, $D6, tie, ...` (docs/21 §17.4) — and the
    // pitch-slide feature depends on the span being right: a note drawn only as wide as its own deltaTime
    // has no room for the bend to appear in.
    //
    // The rule matches the one `piano_roll.cpp` already uses to decide which note a tie extends: a REST or a
    // new NOTE ends the run, a CONTROL event does not. Song-level Tempo/Meter markers are stepped over for
    // the same reason — they are not part of this voice.
    //
    // LOOP AND JUMP MARKERS ARE STEPPED OVER TOO, and that is a correction. They were treated as end-of-note
    // on the reasoning that "past a branch the bytes are not this note's continuation" — which is wrong for
    // the shape AKAO actually writes. MEASURED on `415 The Birth of God` track 2:
    //
    //   [44] op=3B Note  tick=4128 dur=10 delta=12 key=77
    //   [45] op=C9 Loop  tick=4140              <-- the marker sits BETWEEN the note and its first tie
    //   [46] op=87 Tie   tick=4140
    //
    // The fold stopped at the marker, so the note measured its own 12 ticks instead of the ~384 its ties
    // span — while track 1 of the SAME song, whose tied run carries no marker, measured 384 and drew
    // correctly. A `0xC8`/`0xC9` repeat is a control-flow annotation with no duration and no voice: it does
    // not re-attack and does not release, so the tie after it still continues the sounding note. With the
    // fold fixed, tracks 2-5 of that song get their real span and their pitch slides become visible, which
    // is the user's own report ("the outline isn't bent") traced to its cause.
    if (e.category == Category::Tie) {
      end = std::max(end, std::max(e.tick, 0) + std::max(std::max(e.deltaTime, e.duration), 0));
      continue;
    }
    if (e.category == Category::Control || e.category == Category::Tempo ||
        e.category == Category::Meter || e.category == Category::Loop ||
        e.category == Category::Jump) {
      continue;
    }
    break;
  }
  return std::max(end - start, 1);
}

std::int32_t writtenTicksOfNote(const Track& track, std::size_t noteEventIndex) noexcept {
  return writtenTicksOfNote(std::span<const Event>(track.events), noteEventIndex);
}

std::int32_t audibleTicksOfNote(std::span<const Event> events, std::size_t noteEventIndex) noexcept {
  if (noteEventIndex >= events.size()) return 0;
  const Event& note = events[noteEventIndex];
  const std::int32_t start = std::max(note.tick, 0);
  std::int32_t end = start + std::max(note.duration, 1);
  // The player's own rule, so the drawn length cannot disagree with the sound: a Tie retargets the pending
  // note-off to `tie.tick + tie.deltaTime`, and `deltaTime` (not `duration`) is what it extends by.
  //
  // ONLY THE NEXT NOTE ENDS THE WALK, exactly as in the Player (player.cpp replaces `pendingNoteOff` only
  // when a Note is scheduled; a Tie extends it whatever sits in between). This walk used to stop at the
  // first non-Tie event, so a control between a note and its tie dropped the tie. The IT importer bakes a
  // volume slide as one level event per tick, and those land between a note and its ties, so every tied
  // note under a slide was measured at its first span and the IT writer cut it there (the user's
  // 2026-11-07 report: "notes are STILL getting cut short and arbitrarily... during volume slides"). The
  // early end was always computed; it became audible once `===` released through the ADSR envelope.
  for (std::size_t i = noteEventIndex + 1; i < events.size(); ++i) {
    const Event& e = events[i];
    if (e.category == Category::Note || e.category == Category::End) break;
    if (e.category != Category::Tie) continue;
    end = std::max(end, std::max(e.tick, 0) + std::max(e.deltaTime, 0));
  }
  return std::max(end - start, 1);
}

std::int32_t audibleTicksOfNote(const Track& track, std::size_t noteEventIndex) noexcept {
  return audibleTicksOfNote(std::span<const Event>(track.events), noteEventIndex);
}

const char* categoryName(Category category) noexcept {
  switch (category) {
    case Category::Note: return "Note";
    case Category::Tie: return "Tie";
    case Category::Rest: return "Rest";
    case Category::Control: return "Control";
    case Category::Loop: return "Loop";
    case Category::Jump: return "Jump";
    case Category::End: return "End";
    case Category::Tempo: return "Tempo";
    case Category::Meter: return "Meter";
    case Category::Unknown: return "Unknown";
  }
  return "Unknown";
}

// THE OVERLAY'S DRUM KITS, decoded once at import (see the field's comment in akao_seq.h). The walk
// and the record layout are the Player's own (player.cpp's drumKits_ block), mirrored so the model and
// the audio cannot disagree about what a 0xEC names.
void Sequence::decodeDrumKits(std::span<const std::uint8_t> image) {
  drumKits.clear();
  if (image.empty()) return;
  for (const auto& track : tracks) {
    for (const auto& e : track.events) {
      if (e.opcode != 0xEC) continue;
      const auto rel = static_cast<std::int16_t>(e.raw[0] | (e.raw[1] << 8));
      const std::int64_t target = static_cast<std::int64_t>(e.offset) + 3 + rel;
      if (target < 0) continue;
      bool known = false;
      for (const auto& kit : drumKits) {
        if (kit.target == static_cast<std::uint32_t>(target)) {
          known = true;
          break;
        }
      }
      if (known) continue;
      const std::int64_t at = static_cast<std::int64_t>(offset) + target;
      // VERSION_2's records are six bytes (the sixth is the record's own reverb flag); VERSION_1_0's are
      // five. The stride is a property of the SEQUENCE, so one field on the model carries it and every
      // reader — this decode, the Player's own parse, the export-side bake — asks the same question.
      const std::size_t stride = drumKitRecordBytes >= 5 ? drumKitRecordBytes : 5;
      if (at < 0 ||
          at + static_cast<std::int64_t>(12 * stride) > static_cast<std::int64_t>(image.size())) {
        continue;
      }
      DrumKit kit;
      kit.target = static_cast<std::uint32_t>(target);
      for (int k = 0; k < 12; ++k) {
        const std::size_t o = static_cast<std::size_t>(at) + static_cast<std::size_t>(k) * stride;
        DrumRecord record;
        record.articulation = image[o + 0];
        record.relUnityKey = image[o + 1];
        record.attenuation =
            static_cast<std::uint16_t>(image[o + 2] | (image[o + 3] << 8));
        record.pan = static_cast<std::uint8_t>(image[o + 4] & 0x7F);
        if (stride >= 6) record.reverb = image[o + 5] != 0;
        bool allZero = true;
        for (std::size_t b = 0; b < stride; ++b) {
          if (image[o + b] != 0) {
            allZero = false;
            break;
          }
        }
        record.used = !allZero && !(stride >= 6 && record.articulation == 0 && record.attenuation == 0);
        kit.records[static_cast<std::size_t>(k)] = record;
      }
      drumKits.push_back(kit);
    }
  }
}

std::vector<std::uint32_t> findSequences(std::span<const std::uint8_t> image) {
  std::vector<std::uint32_t> found;
  if (image.size() < kHeaderSize) return found;

  for (std::size_t i = 0; i + kHeaderSize <= image.size(); ++i) {
    if (image[i] != 'A' || image[i + 1] != 'K' || image[i + 2] != 'A' || image[i + 3] != 'O') {
      continue;
    }
    const std::uint32_t trackBits = readLe32(&image[i + kTrackBitsOffset]);
    if ((trackBits & ~kMaxTrackBits) != 0) continue;

    const int tracks = std::popcount(trackBits);
    if (tracks <= 0 || tracks > kMaxTracks) continue;

    const std::uint16_t size = readLe16(&image[i + 6]);
    const std::uint32_t length = 0x10u + size;
    if (length < kHeaderSize) continue;
    if (i + length > image.size()) continue;

    // The track pointer table must be present and every pointer must land inside the sequence.
    bool pointersOk = true;
    for (int t = 0; t < tracks && pointersOk; ++t) {
      const std::uint32_t p = kTrackPointerTable + static_cast<std::uint32_t>(t) * kTrackPointerSize;
      if (p + kTrackPointerSize > length) {
        pointersOk = false;
        break;
      }
      const std::uint32_t trackOffset =
          p + static_cast<std::uint32_t>(kTrackPointerSize) + readLe16(&image[i + p]);
      if (trackOffset >= length) pointersOk = false;
    }
    if (!pointersOk) continue;

    found.push_back(static_cast<std::uint32_t>(i));
  }
  return found;
}

Result<Sequence> decodeAt(std::span<const std::uint8_t> image, std::uint32_t imageVma,
                          std::uint32_t offset) {
  if (static_cast<std::size_t>(offset) + kHeaderSize > image.size()) {
    return fail<Sequence>(Code::NoSequence, "not enough bytes for an AKAO header at that offset",
                          offset);
  }
  if (image[offset] != 'A' || image[offset + 1] != 'K' || image[offset + 2] != 'A' ||
      image[offset + 3] != 'O') {
    return fail<Sequence>(Code::NoSequence, "no \"AKAO\" signature at that offset", offset);
  }

  const std::uint32_t trackBits = readLe32(&image[offset + kTrackBitsOffset]);
  if ((trackBits & ~kMaxTrackBits) != 0) {
    return fail<Sequence>(Code::NoSequence,
                          "track allocation bits above bit 23 are set; this is not a VERSION_1_0 header",
                          offset + kTrackBitsOffset);
  }

  const std::uint16_t id = readLe16(&image[offset + 4]);
  const std::uint16_t size = readLe16(&image[offset + 6]);
  const std::uint16_t reverbType = readLe16(&image[offset + 8]);
  const std::uint32_t length = 0x10u + size;

  if (static_cast<std::size_t>(offset) + length > image.size()) {
    return fail<Sequence>(Code::CorruptHeader,
                          "declared length " + std::to_string(length) +
                              " runs past the image end",
                          offset + 6);
  }

  const int trackCount = std::popcount(trackBits);
  if (trackCount <= 0 || trackCount > kMaxTracks) {
    return fail<Sequence>(Code::CorruptHeader,
                          "track allocation bits give " + std::to_string(trackCount) + " tracks",
                          offset + kTrackBitsOffset);
  }

  const auto seq = image.subspan(offset, length);

  Sequence out;
  out.offset = offset;
  out.vma = imageVma + offset;
  out.id = id;
  out.size = size;
  out.reverbType = reverbType;
  out.trackBits = trackBits;
  out.length = length;
  out.ppqn = kPpqn;
  std::memcpy(out.timestamp, image.data() + offset + 0x0A, sizeof(out.timestamp));

  for (int i = 0; i < trackCount; ++i) {
    const std::uint32_t p = kTrackPointerTable + static_cast<std::uint32_t>(i) * kTrackPointerSize;
    if (p + kTrackPointerSize > length) {
      return fail<Sequence>(Code::CorruptHeader, "track pointer table runs past the sequence",
                            offset + p);
    }
    const std::uint32_t trackOffset =
        p + static_cast<std::uint32_t>(kTrackPointerSize) + readLe16(&seq[p]);

    auto track = decodeTrack(seq, trackOffset, static_cast<std::size_t>(i) + 1);
    if (!track.ok()) {
      const Code code = track.error.code;
      const std::string detail = track.error.detail;
      return fail<Sequence>(code, detail, offset + track.error.offset);
    }
    for (const auto& ev : track.value.events) {
      if (ev.category == Category::Note) ++out.noteCount;
    }
    out.tracks.push_back(std::move(track.value));
  }

  return Result<Sequence>{std::move(out), Error{}};
}

Result<Sequence> decode(std::span<const std::uint8_t> image, std::uint32_t imageVma) {
  const auto candidates = findSequences(image);
  if (candidates.empty()) {
    return fail<Sequence>(Code::NoSequence, "no AKAO sequence header found in the image");
  }
  return decodeAt(image, imageVma, candidates.front());
}

std::string timestampText(const Sequence& seq) {
  char buf[32];
  const std::uint8_t* t = seq.timestamp;
  for (int i = 0; i < 6; ++i) {
    if ((t[i] >> 4) > 9 || (t[i] & 0x0F) > 9) return "unknown";
  }
  // BCD, and the year is a two-digit offset from 1900 (VGMTrans adds 0x1900 to the raw byte).
  std::snprintf(buf, sizeof(buf), "%02X%02X-%02X-%02X %02X:%02X:%02X", 0x19,
                static_cast<unsigned>(t[0]), static_cast<unsigned>(t[1]),
                static_cast<unsigned>(t[2]), static_cast<unsigned>(t[3]),
                static_cast<unsigned>(t[4]), static_cast<unsigned>(t[5]));
  // buf currently reads "19YY-MM-DD HH:MM:SS"; the year is printed as 0x19 followed by the BCD
  // year, which is exactly the VGMTrans convention (0x1900 + year_bcd).
  return buf;
}

namespace {

void appendLine(std::string& out, const char* format, ...) {
  char buf[256];
  va_list args;
  va_start(args, format);
  std::vsnprintf(buf, sizeof(buf), format, args);
  va_end(args);
  out += buf;
  out += '\n';
}

}  // namespace

std::string toText(const Sequence& seq, bool includeEvents) {
  std::string out;
  out.reserve(includeEvents ? std::size_t{1} << 20 : std::size_t{512});

  appendLine(out, "akao-sequence");
  appendLine(out, "id %u", seq.id);
  appendLine(out, "size 0x%X", seq.size);
  appendLine(out, "reverb %u", seq.reverbType);
  appendLine(out, "length 0x%X", seq.length);
  appendLine(out, "timestamp %s", timestampText(seq).c_str());
  appendLine(out, "ppqn %d", seq.ppqn);
  appendLine(out, "trackBits 0x%06X", seq.trackBits);
  appendLine(out, "tracks %zu", seq.tracks.size());
  appendLine(out, "notes %zu", seq.noteCount);

  for (std::size_t ti = 0; ti < seq.tracks.size(); ++ti) {
    const Track& track = seq.tracks[ti];
    appendLine(out,
               "track %zu offset 0x%X events %zu endTick %d resolution %s loopPoint 0x%X "
               "notesBeforeOctave %zu",
               ti + 1, track.offset, track.events.size(), track.endTick,
               track.reachedEnd ? "end" : (track.loops ? "loop" : "unresolved"), track.loopPoint,
               track.notesBeforeOctave);
    if (!includeEvents) continue;

    for (const Event& e : track.events) {
      appendLine(out,
                 "event t=%zu off=0x%X op=0x%02X tick=%d cat=%s name=%s d=%d dur=%d key=%d "
                 "op1=%d sop=%d target=0x%X raw=%02X%02X%02X",
                 ti + 1, e.offset, e.opcode, e.tick, categoryName(e.category), e.mnemonic,
                 e.deltaTime, e.duration, e.key, e.operand, e.signedOperand, e.target, e.raw[0],
                 e.raw[1], e.raw[2]);
    }
  }
  return out;
}

const char* opcodeMnemonic(std::uint8_t opcode) noexcept {
  if (opcode < 0xA0) return "?";  // note bytes are named by their Category, not by this table
  const OpInfo& info = kOpTable[opcode - 0xA0];
  return info.mnemonic != nullptr ? info.mnemonic : "?";
}

}  // namespace akseq::codec::akao
