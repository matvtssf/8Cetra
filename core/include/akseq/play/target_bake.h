// Akao Sequencer — the TARGET-DRIVER BAKE CONTRACT.
//
// THE USER'S 2026-10-18 REPORT, which this module exists for:
//
//   "In Final Fantasy IV, V, VI, and VII the VU meters should be 1:1 for tracks to VU hardware meters.
//    They're not. I'm seeing playback voices on channels higher than 8 for the SNES music. If the FF4/5/6
//    drivers are working the way they should, they should SOUND LIKE FF4/FF5/FF6, not like FF7 or FF8 or
//    FF9. ... If I am importing FF6 music, and choosing the FF4 driver, I am expecting: the drums to be
//    baked as sequences; all samples that have ADSRs typically applied to them converted to GAIN envelope,
//    and for the ADSR to be used as release like FF4 does it; no legato or slurring, but slurs being
//    converted to pitch shifts and legatos to be ignored; if there's tremolo and that's not supported by
//    the driver, those baked as volume commands. ... ALL selected drivers must change the way the sequencer
//    plays, disabling features that the specific selected driver does not use, and utilizing the quirks
//    that the selected drivers utilize."
//
// WHAT THIS IS. The loaded Sequence is always the FF7-shaped EDITING model (the format every editor
// operation in this application is written against). Selecting an output driver changes how that model is
// PLAYED and EXPORTED, without changing the model: `bakeForTargetDriver` returns a COPY of the sequence
// (plus, when needed, a modified copy of the sample bank) in which the target driver's own expectations
// hold. The caller — the shell's playback/preview loader and, through the encoders, the exporters — uses
// the baked copy; the editor keeps the original.
//
// THE RULES BELONG TO THE TARGET DRIVER, and each of FF4/FF5/FF6 owns its own file:
//
//   target_bake_ff4.cpp   FF4 (AKAO SNES V1): no ADSR command at all. Instruments carry GAIN envelopes and
//                         the sequence may only override the RELEASE (`$DD GainRelease`). So a baked FF4
//                         model has its ADSR overrides folded into the instrument's envelope (the ADSR's
//                         decay/attack approximated as the GAIN trajectory, its release kept as the release
//                         only), never left as per-note ADSR field commands. No slur command: a slur is
//                         rewritten as the pitch shift it produces (a tie/pitch offset on the second note),
//                         and a legato command is dropped. Tremolo has no LFO command: it is baked as a
//                         series of volume commands. Drums have no drum mode: each drum hit is baked as an
//                         explicit program-change + note pair from the target bank's percussion
//                         articulations, so the result is a sequence of ordinary notes.
//   target_bake_ff5.cpp   FF5 (AKAO SNES V3): ADSR commands exist, so the model's ADSR overrides are legal
//                         and are kept; the release-only limitation and the FF4 GAIN bake do not apply.
//                         Slur is not a V3 command: slurs become pitch shifts, legato is dropped. Tremolo is
//                         supported by V3 and stays. Drums are sequences in FF5 too, so drum hits are baked
//                         into program-change + note pairs.
//   target_bake_ff6.cpp   FF6 (AKAO SNES V4): ADSR commands, a real slur command and tremolo exist, so those
//                         are kept; what FF6 lacks (and what a source from another game may carry) is baked
//                         away per the V4 command table. FF6's drum handling is per-program (the program IS
//                         the sample), so drum hits are baked into explicit program changes to the FF6
//                         bank's drum rows.
//
// ECHO/Reverb is NOT this module's job: `codec::snes::reverbToEcho` converts the PlayStation reverb to the
// target's hardcoded S-DSP echo, and the caller assigns it to the baked model's `snesEcho`. This module
// never touches `snesEcho` — a bake must not invent echo settings, because those are the driver's own and
// are measured in the docs (FF4 EDL 5 / EFB 0x46 / FIR set 0; FF5 and FF6 EDL 5 / EFB 0x64 / identity FIR,
// docs/31 §2.3, §5.2 and docs/44 §5.2.1, docs/50 §9.2-§9.3).
//
// WHAT A BAKE MUST NOT DO. It must not change the song's notes, timing, tempo, loop points or track count
// beyond the conversions named above; it must not silently drop a note; every conversion and every drop is
// counted in `TargetBakeReport` and named in `diagnostics`. It must not mutate its input (const reference;
// the result owns its copy). It must be deterministic.
//
// HONEST LIMITS, stated here because the first version cannot close them all: a GAIN envelope is a
// piecewise-linear rate; the PlayStation SPU has only ADSR, so "GAIN" is approximated by an ADSR envelope
// built from the same measured rate table (docs/45) and the report says so per instrument; FF6's animated
// FIR and per-song drum mappings are named when they cannot be derived.

#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::play {

// ONE CONVERSION, ONE ACCOUNTING LINE. Every member says what happened so the shell can show the user
// what choosing that driver did to their music (and so a test can prove the bake actually ran rather than
// that the two models merely happened to be equal).
struct TargetBakeReport {
  // The driver this bake was for ("ff4"/"ff5"/"ff6"), and whether a bake happened at all. A bake is
  // skipped (baked=false, empty counts) when the target is the model's own native driver or not a
  // SNES writer this module owns; the caller keeps the unbaked model in that case.
  std::string targetDriverId;
  bool baked = false;

  // Drums: source drum-mode hits (0xEC DrumOn's kit) rewritten as explicit program-change + note pairs on
  // the target bank's percussion articulations. Counts HITS, and says how many hits had no target
  // articulation (those are counted in droppedEvents and named).
  int drumHitsBaked = 0;
  int drumHitsUnmapped = 0;

  // ADSR/GAIN: per-note ADSR field commands folded into the target instrument envelope (FF4 GAIN bake:
  // attack+decay+sustain folded, release kept). `adsrReleaseKept` counts the release-only overrides that
  // remain expressible.
  int adsrEventsBaked = 0;
  int adsrReleaseKept = 0;
  // THE OTHER DIRECTION: FF4's GAIN-derived per-instrument envelope written into an FF5/FF6 target's OWN ADSR
  // commands (attack, decay+sustain and sustain-rate after each program change), so an FF4 source exported to
  // V3/V4 reproduces FF4's instrument shape instead of letting the target driver's own per-instrument table
  // decide. `gainToAdsrEvents` counts the commands written, `gainToAdsrInstruments` the instrument selections
  // given one. FF4's GAIN RELEASE has no V3/V4 operand (the S-DSP's release is the hardwired KOFF), so it is
  // named in the diagnostics rather than invented. The reverse direction is `adsrEventsBaked` above; the
  // report names both by name ("ADSR -> GAIN" / "GAIN -> ADSR").
  int gainToAdsrEvents = 0;
  int gainToAdsrInstruments = 0;

  // Voice/articulation quirks the target lacks: a slur (0xCC/0xCD class) rewritten as the pitch shift it
  // produces, a legato command dropped, a tremolo command baked as volume events.
  int slursToPitchShift = 0;
  int legatoDropped = 0;
  int tremoloBakedToVolume = 0;

  // Everything else the target cannot express, counted once per event class with the class named in
  // `diagnostics` (one line per class, with the count).
  int droppedEvents = 0;

  // The honest words for the surface that reports the bake: one line per conversion class with the target's
  // own vocabulary (e.g. "12 slur(s) written as pitch shifts: AKAO SNES V1 has no slur command"), plus any
  // per-instrument approximation note from the GAIN bake. Never empty when `baked` is true.
  std::vector<std::string> diagnostics;
};

// THE RESULT OWNS ITS COPIES. `bank` is the bank the baked model must be played against: usually the
// caller's own banner (shared_ptr copied), but the FF4 GAIN bake may return a modified copy with the
// instrument envelopes rewritten — the input bank is never mutated.
struct TargetBakeResult {
  codec::akao::Sequence sequence;
  std::shared_ptr<const AkaoBank> bank;
  TargetBakeReport report;
};

// Bake `sequence` (the FF7-shaped editing model, decoded from ANY source driver) for `targetDriverId`.
//
// `sourceDriverId` is the driver the document came from ("ff4"/"ff5"/"ff6"/"ff7"/"ff8"/"ff9"/"nes..."); a
// same-family same-game pair returns `baked=false` because the model's own driver is already the target
// (a real FF5 `Sequence` is V3-native in this application's model only in the sense that the model is
// FF7-shaped; the imported bank and the snapshot echo make it sound like FF5, so no bake is needed).
//
// `bank` is the sample bank the model currently plays against. For an FF4/FF5/FF6 target this is expected to
// be the TARGET game's bank (the mapping modal's job, `buildFf4BankForImport` / `buildFf5BankForImport` /
// `buildFf6BankForImport`); a bake whose target bank is still the FF7 bank does not fail — it reports that
// the envelope/drum bake could not be completed (diagnostics say so) rather than pretending.
//
// `targetDriverId` is validated against the driver registry; an unknown id, or a non-SNES writer, returns
// `report.baked=false` with a named diagnostic and an unchanged copy. The function never throws.
[[nodiscard]] TargetBakeResult bakeForTargetDriver(
    const codec::akao::Sequence& sequence, std::shared_ptr<const AkaoBank> bank,
    std::string_view targetDriverId, std::string_view sourceDriverId);

// THE ONE LIST OF TARGETS THIS MODULE OWNS A BAKE FOR: the AKAO Super Famicom writers, "ff4" (V1), "ff5"
// (V3), "ff6" (V4), "ct" (Chrono Trigger's rearranged V4-CT, docs/94) and "rd" (Radical Dreamers'
// V4-BSGAME, docs/137). It is NOT `config::isSnesWriterDriverId`, which also answers true for the non-AKAO
// SPC700 writers (actraiser/actraiser2/smw/sd2/sd3/smrpg): those carry their own bytes and this bake has no
// rule set for them.
//
// WHY IT IS PUBLIC. `bakeForTargetDriver` asks it, and so must every caller that decides whether a session
// takes the S-DSP target path at all — the playback funnel (`ui/playback.cpp`), which used to spell its own
// `ff4 || ff5 || ff6` chain. That second copy is what made a Chrono Trigger conversion play its FF7-shaped
// model unbaked: measured 2026-12-06 on Xenogears `103 Bonds of Sea and Fire` under `--output-driver ct`,
// `target bake target=ct source=xgpsx baked=no` while the same song under `ff6` reported `baked=yes`. One
// question, one answer; a driver added here reaches every caller in the same commit.
[[nodiscard]] bool isAkaoSnesBakeTarget(std::string_view targetDriverId) noexcept;

}  // namespace akseq::play
