// Akao Sequencer — the measured VIRTUAL VOICE capability of the software-based output drivers.
//
// WHY THIS FILE EXISTS. The user, 2026-11-13, reading docs/187: *"we need to support it saying how many
// virtual voices can play at once."* The target-driver note (ui/song_list_dialog.cpp) names a software
// engine's channel count; this file is the other half of that sentence — how many sounds the engine can
// actually have SOUNDING at once. The numbers are measurements, not guesses:
//
//   * NINTENDO 64 — AudioSeq / MML (docs/187 §187.3, from the decompiled engine and its audio specs):
//     each sequence player has 16 channels x up to 4 layers, but the SIMULTANEOUS note limit is the engine's
//     NOTE POOL: 16 notes in Super Mario 64's US audio spec (`sm64/src/audio/data.c` default preset
//     "frequency 32000, 16 notes") and 24 in Ocarina of Time's `gAudioSpecs[18]` / Majora's Mask's
//     `gAudioSpecs[21]` (a few OoT/MM specs state 22/23/28/16). The pool is what makes the release overlap
//     real: `AudioSeq_SeqLayerProcessScriptStep1` DECAYS the previous note and `Step5` allocates a NEW note
//     from the pool, so a released note keeps sounding under the next one (SM64's
//     `seq_channel_layer_note_decay` + `alloc_note` are the same behaviour).
//   * IMPULSE TRACKER — 64 channels; IT2's player sounds up to 256 virtual voices, and a retriggered
//     channel keeps the previous note alive when the instrument's New Note Action is "note off"
//     (0x11 = 2 per `codec/it/it_module.h`'s measured mapping 0 cut, 1 continue, 2 note off, 3 note fade).
//     The writer now declares that action (see it_write.cpp), so the release tail is a real virtual voice.
//
// RELATION TO THE OTHER FACTS. `MusicSystemDriver::budget` is the SOURCE format's capacity, and
// `config::PlaybackProfile` (docs/189 D189-5) declares the PLAYBACK unit's engine and voice pool. This header
// is the measured per-driver virtual-voice capability — the figure the target note quotes for a driver whose
// engine has no renderer yet. It is a COORD handoff: when the playback rework carries the per-ABI note pool
// in `PlaybackProfile`, this file's data folds into it and this header goes away (the rework session held
// config/driver.h when this landed; see AGENT_CHECKIN and docs/190).
#pragma once

#include <string_view>

namespace akseq::config {

struct VirtualVoiceFacts {
  // How many notes the engine can have SOUNDING AT ONCE. For the N64 this is the per-game note pool, which
  // differs between games, so the target note states the range rather than one game's number.
  int simultaneousNotesMin = 0;
  int simultaneousNotesMax = 0;
  // The engine's virtual-voice capability (a released/retriggered note can keep sounding in its own voice
  // beyond the channel the note started on). 0 = one voice per channel, no extra virtual voices.
  int virtualVoices = 0;
};

// Empty facts (all zero) for every driver that does not sound its channels in software — the console rows
// count hardware voices instead and the target note keeps its hardware wording.
[[nodiscard]] constexpr VirtualVoiceFacts virtualVoicesForDriver(std::string_view driverId) noexcept {
  if (driverId == "n64") {
    // SM64's note pool is 16, OoT's and MM's default audio specs are 24 (docs/187 §187.3); the writer/engine
    // range the target note quotes is therefore 16-24. A released note keeps its voice (note-pool allocation),
    // so the virtual-voice figure is the pool itself.
    return VirtualVoiceFacts{16, 24, 24};
  }
  if (driverId == "it") {
    // 64 tracker channels, and IT2's player sounds up to 256 virtual voices; the writer's NNA=note-off makes
    // a retrigger release the previous note into one of them (docs/190).
    return VirtualVoiceFacts{64, 64, 256};
  }
  return VirtualVoiceFacts{};
}

}  // namespace akseq::config
