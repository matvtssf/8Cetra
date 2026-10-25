#pragma once

// THE METRONOME (the user, 2026-10-24: "okay let's add a button in the transport pane ... It will be a metronome.
// There are wav files in the sound folder which we will tie to. Beat 1 will always be beat 1, beat 2 will play for
// every subsequent beat (EXCEPT..if the song is 4/4 then always play beat3_ding). This is kind of an easter egg, this
// metronome is the same metronome sound used in FF5 so it would be fun for people").
//
// THE RULE, as arithmetic, because it is the whole feature:
//
//   beat 1 of every measure                     -> Beat1.wav
//   any later beat, in a NON-4/4 measure        -> Beat2.wav
//   beat 3 of a 4/4 measure                     -> Beat3_ding.wav
//   every other later beat of a 4/4 measure     -> Beat2.wav
//
// It lives in a header rather than inside the transport bar so the self-test can compare the rule the audio path uses
// against the user's sentence, instead of against a second copy of the same branch.

#include <algorithm>
#include <cstdint>

namespace akseq::ui {

// The three sounds, in the order the loader reads them.
enum class MetronomeSound : int {
  Beat1 = 0,
  Beat2 = 1,
  Beat3Ding = 2,
};

inline constexpr int kMetronomeSoundCount = 3;

// WHICH SOUND SET THE CLICK USES (the user, 2026-10-24: "a selection for using nostalgic sounds, or regular beep
// track"). The nostalgic set is the Final Fantasy V metronome shipped in `sound/`; the beep set is synthesised in
// `Playback` so the app needs no extra assets and a user who does not want the easter egg still gets an exact grid.
enum class MetronomeSoundSet : int {
  Nostalgic = 0,  // Beat1.wav / Beat2.wav / Beat3_ding.wav
  Beep = 1,       // two short tones, accented on beat 1
};

inline constexpr int kMetronomeSoundSetCount = 2;

// WHICH SOUND A BEAT PLAYS. `beatInMeasure` is 0-based (0 is the downbeat), `beatsPerMeasure` the song's numerator.
[[nodiscard]] constexpr MetronomeSound metronomeSoundForBeat(int beatInMeasure, int beatsPerMeasure) noexcept {
  const int beat = std::max(0, beatInMeasure);
  const int beats = std::max(1, beatsPerMeasure);
  if (beat == 0) return MetronomeSound::Beat1;
  // THE 4/4 EXCEPTION IS THE WHOLE REASON THIS IS A FUNCTION: in any other metre beat 3 is just another beat.
  if (beats == 4 && beat == 2) return MetronomeSound::Beat3Ding;
  return MetronomeSound::Beat2;
}

// The file each sound is loaded from, in the song's `sound/` folder.
[[nodiscard]] constexpr const char* metronomeFileName(MetronomeSound sound) noexcept {
  switch (sound) {
    case MetronomeSound::Beat1: return "Beat1.wav";
    case MetronomeSound::Beat2: return "Beat2.wav";
    case MetronomeSound::Beat3Ding: return "Beat3_ding.wav";
  }
  return "Beat1.wav";
}

}  // namespace akseq::ui
