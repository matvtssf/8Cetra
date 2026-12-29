// Akao Sequencer — the one session-document -> hub dispatch (docs/189 P2d). See document.h.

#include "akseq/hub/document.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/hub/psx_projection.h"
#include "akseq/hub/snes_projection.h"
#include "akseq/hub/lufia_projection.h"
#include "akseq/hub/source_byte_projection.h"

#include <string_view>
#include <utility>

namespace akseq::hub {
namespace {

// The AKAO SNES generations keep their own S-DSP material lane (the echo state), so they use the SNES adapter;
// every other AKAO-tagged document uses the generic walk. This is the same fact `project_hub.cpp` used to spell
// as a local id list (docs/156 H4); it is here now so a caller cannot drift from it.
//
// "sd2" IS AN AKAO SNES GENERATION AND WAS MISSING (2026-11-15). The app names an SD2 session `sd2`
// (`akaoV3ProfileId(AkaoV3Profile::Sd2)`, ui/shell.cpp), and this list decided the projection for every
// AKAO-converted document. With it absent, a Seiken Densetsu 2 session fell through to the PSX adapter, which
// declares its bank rows `psx_adpcm @ 44100 Hz` instead of `brr @ 32000` and carries NO S-DSP echo state: the
// native engine then sounded every note sourceRate/hostRate too high and lost the song's echo - the user's
// "Seiken Densetsu 2: notes are out of tune, some tempos are off, some echo settings are way off". The other
// SNES ids were already here, which is why only SD2 failed this way.
bool isSnesAkaoSourceDriver(std::string_view id) noexcept {
  return id == "ff4" || id == "ff5" || id == "ff6" || id == "ct" || id == "rd" || id == "sd2";
}

SourceByteProjectionOptions sourceByteOptions(const DocumentProjectionOptions& options) {
  SourceByteProjectionOptions out;
  out.sourceDriver = options.sourceDriver;
  out.sourceName = options.sourceName;
  out.sourceContainer = options.sourceContainer;
  out.decodedAt = options.decodedAt;
  out.nativeAnchor = options.nativeAnchor;
  out.loopStartTick = options.loopStartTick;
  out.loopEndTick = options.loopEndTick;
  out.loopKind = options.loopKind;
  out.loopExecutions = options.loopExecutions;
  return out;
}

SnesProjectionOptions snesOptions(const DocumentProjectionOptions& options) {
  SnesProjectionOptions out;
  out.sourceDriver = options.sourceDriver;
  out.sourceName = options.sourceName;
  out.sourceContainer = options.sourceContainer;
  out.decodedAt = options.decodedAt;
  out.nativeAnchor = options.nativeAnchor;
  out.velocities = options.velocities;
  return out;
}

NesProjectionOptions nesOptions(const DocumentProjectionOptions& options) {
  NesProjectionOptions out;
  out.sourceDriver = options.sourceDriver;
  out.sourceName = options.sourceName;
  out.sourceContainer = options.sourceContainer;
  out.decodedAt = options.decodedAt;
  out.nativeAnchor = options.nativeAnchor;
  return out;
}

PsxProjectionOptions psxOptions(const DocumentProjectionOptions& options) {
  PsxProjectionOptions out;
  out.sourceDriver = options.sourceDriver;
  out.sourceName = options.sourceName;
  out.sourceContainer = options.sourceContainer;
  out.decodedAt = options.decodedAt;
  out.nativeAnchor = options.nativeAnchor;
  out.velocities = options.velocities;
  return out;
}

}  // namespace

DocumentProjectionResult projectDocument(const codec::akao::Sequence& sequence,
                                         const play::AkaoBank* bank,
                                         const DocumentProjectionOptions& options) {
  DocumentProjectionResult result;
  switch (sequence.driver) {
    case codec::akao::SourceDriver::NinSnes:
    case codec::akao::SourceDriver::SuzukiSnes:
    case codec::akao::SourceDriver::CapcomSnes:
    case codec::akao::SourceDriver::KonamiSnes:
    case codec::akao::SourceDriver::SnesMod: {
      SourceByteProjectionResult projection =
          projectSourceByteSequence(sequence, bank, sourceByteOptions(options));
      result.score = std::move(projection.score);
      result.report = std::move(projection.report);
      result.projected = true;
      return result;
    }
    case codec::akao::SourceDriver::Nes: {
      NesProjectionResult projection = projectNesSequence(sequence, bank, nesOptions(options));
      result.score = std::move(projection.score);
      result.report = std::move(projection.report);
      result.projected = true;
      return result;
    }
    case codec::akao::SourceDriver::LufiaSnes: {
      // THE LUFIA ADAPTER (docs/189 189.10.2): the Neverland stream reads through its own canonical events and the
      // dialect-aware lane walk - never the AKAO walk (its 0xC8/0xC9/0xCA and 0xA3/0xA8/0xA9 bytes are short notes).
      LufiaProjectionOptions lufiaOptions;
      lufiaOptions.sourceName = options.sourceName;
      lufiaOptions.sourceContainer = options.sourceContainer;
      lufiaOptions.decodedAt = options.decodedAt;
      lufiaOptions.driverId = options.sourceDriver;
      lufiaOptions.nativeAnchor = options.nativeAnchor;
      lufiaOptions.loopStartTick = options.loopStartTick;
      lufiaOptions.loopEndTick = options.loopEndTick;
      lufiaOptions.loopKind = options.loopKind;
      lufiaOptions.loopExecutions = options.loopExecutions;
      LufiaProjectionResult projection = projectLufiaSequence(sequence, bank, lufiaOptions);
      if (!projection.projected) {
        result.reason = projection.reason;
        return result;
      }
      result.score = std::move(projection.score);
      result.report = std::move(projection.report);
      result.projected = true;
      return result;
    }
    default:
      // AN UNRECOGNISED SOURCE DRIVER IS REFUSED BY NAME, never half-projected (the dispatch contract test).
      result.reason = "no hub adapter covers this source driver (unrecognised SourceDriver value)";
      return result;
    case codec::akao::SourceDriver::Akao:
      break;
  }
  if (isSnesAkaoSourceDriver(options.sourceDriver)) {
    SnesProjectionResult projection = projectSnesSequence(sequence, bank, snesOptions(options));
    result.score = std::move(projection.score);
    result.report = std::move(projection.report);
    result.projected = true;
    return result;
  }
  PsxProjectionResult projection = projectPsxSequence(sequence, bank, psxOptions(options));
  result.score = std::move(projection.score);
  result.report = std::move(projection.report);
  result.projected = true;
  // NAMED GAPS FOR THE EVALUATED MODEL (docs/189 P2d): a MIDI or IT document stored in a project is the
  // CONVERTED `Sequence`; the import-time analysis (MIDI format/division/dropped features, IT's per-note
  // velocity side table and module stats) is not part of it, and the generic walk cannot restore it. Those
  // callers keep their own adapters (`projectMidiImport`/`projectItImport`); this payload says what it is.
  if (options.sourceDriver == "midi" || options.sourceDriver == "it") {
    result.report.push_back(
        "document projection: the " + options.sourceDriver +
        " import's analysis side tables are not stored in the document; this payload carries the converted model "
        "only (per-note velocity for IT / the MIDI analysis facts are NOT in it - named, not silently dropped)");
  }
  return result;
}

}  // namespace akseq::hub
