#include "akseq/codec/snes/lufia_rom.h"
#include "akseq/codec/snes/lufia_spc.h"
#include "akseq/codec/snes/lufia_spc_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/hub/lufia_projection.h"
#include "akseq/codec/snes/lufia_to_akao.h"
#include "akseq/config/driver.h"
#include "akseq/config/target_effects.h"
#include "akseq/edit/song_edit.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/play/timeline_expand.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::vector<std::uint8_t> readFileBytes(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}

bool testSynthetic() {
  using namespace akseq::codec::snes;
  // Build minimal valid 66048-byte SPC with L1 SFC header at $2800
  std::vector<std::uint8_t> spc(0x10200, 0);
  const char magic[] = "SNES-SPC700 Sound File Data v0.30";
  for (std::size_t i = 0; i < sizeof(magic) - 1; ++i) spc[i] = static_cast<std::uint8_t>(magic[i]);
  spc[0x21] = 0x1A;
  spc[0x22] = 0x1A;
  spc[0x23] = 0x1A;
  spc[0x24] = 0x1E;
  spc[0x25] = 0xC3;
  spc[0x26] = 0x16;
  const std::size_t aram = 0x100;
  spc[aram + 0x2800] = 'S';
  spc[aram + 0x2801] = 'F';
  spc[aram + 0x2802] = 'C';
  spc[aram + 0x2803] = 0x48;
  spc[aram + 0x2804] = 'T';
  spc[aram + 0x2805] = 'E';
  spc[aram + 0x2806] = 'S';
  spc[aram + 0x2807] = 'T';
  for (int i = 0; i < 8; ++i) spc[aram + 0x2810 + i] = 0xFF;
  spc[aram + 0x2810] = 0x00;
  spc[aram + 0x2820] = 0x40;
  spc[aram + 0x2821] = 0x28;
  spc[aram + 0x2840] = 0x28;
  spc[aram + 0x2841] = 0x50;
  spc[aram + 0x2842] = 0xFF;
  // Track 0: $F7 00 00, note C4 dur=24 gate=24 vel=127, $FE
  spc[aram + 0x2850] = 0xF7;
  spc[aram + 0x2851] = 0x00;
  spc[aram + 0x2852] = 0x00;
  spc[aram + 0x2853] = 0x30;
  spc[aram + 0x2854] = 0x18;
  spc[aram + 0x2855] = 0x18;
  spc[aram + 0x2856] = 0x7F;
  spc[aram + 0x2857] = 0xFE;

  const auto dec = decodeLufiaSpc(spc);
  if (!dec.ok()) {
    std::fprintf(stderr, "synthetic L1 decode failed: %s\n", dec.error.detail.c_str());
    return false;
  }
  if (dec.value.version != LufiaVersion::Lufia1 || dec.value.songName != "TEST" ||
      dec.value.sequence.tracks[0].endTick != 24) {
    std::fprintf(stderr, "synthetic L1 metadata/ticks mismatch\n");
    return false;
  }
  LufiaTargetOptions opt;
  opt.version = LufiaVersion::Lufia1;
  opt.headTempoPeriod = lufiaTempoPeriodFor(0x48);
  const auto bridged = lufiaToAkao(dec.value.sequence, opt);
  if (bridged.sequence.driver != akseq::codec::akao::SourceDriver::Akao ||
      bridged.sequence.tracks[0].endTick != 24) {
    std::fprintf(stderr, "synthetic L1 bridge failed\n");
    return false;
  }

  // Non-Lufia ARAM must be rejected
  std::vector<std::uint8_t> bad(0x10200, 0);
  const auto badDec = decodeLufiaSpc(bad);
  if (badDec.ok()) {
    std::fprintf(stderr, "bad SPC should have failed\n");
    return false;
  }
  return true;
}

// ---- THE NOTE TOOLS' BINDING: every converted Note names the landed model event it came from (2026-11-21) ----
//
// THE OWNER'S REPORT: "we need to fix note editing any such. In Lufia 1's 'Departure' song, I tried
// transposing a single note up from the piano roll and the second note moved."
//
// The piano roll draws the PLAYER timeline. For a source-byte document that timeline is the BRIDGE's output,
// and a bridge is a RE-TIMED CONVERSION, not a copy: it inserts a `0xC2` reverb command at the head of a
// track, turns the tail of a note's span into rests and ties, and drops commands it cannot speak. So a note's
// index in the roll is NOT its index in the landed model, and `MainWindow::resolveModelEventIndex` resolves a
// grabbed note through the 1-based model-event index the bridge stamps into the converted Note's unused
// `target` field -- the binding `ninspc_to_akao.cpp` and `suzuki_to_akao.cpp` already stamp for their
// families. Lufia's bridge stamped nothing, the resolver's last resort is "the same index", and on Departure
// model event #1 of the edited track is a different note than roll note #1 -- so the drag moved the second
// note and left the grabbed one alone. Nothing refused: a wrong edit is silent by construction.
//
// WHAT THIS PINS, over every song of both corpora:
//   * every converted Note carries a binding (target != 0);
//   * the binding names a model Note (a control/rest/tie there would make the edit refuse instead);
//   * that model Note has the SAME key, so a pitch drag edits the pitch the user grabbed;
//   * `sameIndexEditsADifferentNote` counts the notes the pre-fix fallback would have edited wrongly --
//     printed rather than asserted, because it is the measurement that identifies the class, not a
//     separate requirement (a song can legitimately have them at 0 and still need the binding, e.g. any
//     pitch drag that crosses into a control event).
struct NoteBindingAudit {
  std::size_t rollNotes = 0;
  std::size_t unbound = 0;
  std::size_t boundToNonNote = 0;
  std::size_t boundToOtherKey = 0;
  std::size_t sameIndexEditsADifferentNote = 0;
  std::string firstWitness;
};

void auditNoteBindings(const akseq::codec::akao::Sequence& model,
                       const akseq::codec::akao::Sequence& bridged, const std::string& label,
                       NoteBindingAudit* audit) {
  using akseq::codec::akao::Category;
  const akseq::play::ExpandedTimeline expanded = akseq::play::buildExpandedTimeline(bridged);
  const std::size_t tracks = std::min(model.tracks.size(), expanded.tracks.size());
  for (std::size_t t = 0; t < tracks; ++t) {
    const auto& modelEvents = model.tracks[t].events;
    const auto& rollEvents = expanded.tracks[t].events;
    for (std::size_t i = 0; i < rollEvents.size(); ++i) {
      const akseq::codec::akao::Event& e = rollEvents[i];
      if (e.category != Category::Note) continue;
      ++audit->rollNotes;
      const std::string where = label + ": track " + std::to_string(t) + " roll note #" + std::to_string(i) +
                                " key " + std::to_string(e.key);
      // What the resolver's same-index fallback edits (the shipped behaviour before the binding existed).
      if (i < modelEvents.size() && modelEvents[i].category == Category::Note &&
          modelEvents[i].key != e.key) {
        ++audit->sameIndexEditsADifferentNote;
      }
      if (e.target == 0) {
        ++audit->unbound;
        if (audit->firstWitness.empty()) {
          audit->firstWitness = where + " has NO binding (target=0), so it resolves by index: model event " +
                                std::to_string(i) + " is " +
                                (i < modelEvents.size() ? std::string(categoryName(modelEvents[i].category)) +
                                                              " key " + std::to_string(modelEvents[i].key)
                                                        : std::string("past the model's end"));
        }
        continue;
      }
      const std::size_t m = static_cast<std::size_t>(e.target - 1);
      if (m >= modelEvents.size() || modelEvents[m].category != Category::Note) {
        ++audit->boundToNonNote;
        if (audit->firstWitness.empty()) {
          audit->firstWitness = where + " is bound to model event " + std::to_string(m) +
                                ", which is not a note";
        }
        continue;
      }
      if (modelEvents[m].key != e.key) {
        ++audit->boundToOtherKey;
        if (audit->firstWitness.empty()) {
          audit->firstWitness = where + " is bound to model event " + std::to_string(m) + ", a note of key " +
                                std::to_string(modelEvents[m].key);
        }
      }
    }
  }
}

}  // namespace

int main() {
  if (!testSynthetic()) return 1;

  const fs::path l1Dir(AKSEQ_LUFIA1_DIR);
  const fs::path l2Dir(AKSEQ_LUFIA2_DIR);
  if (!fs::exists(l1Dir) || !fs::exists(l2Dir)) {
    std::printf("SKIP: Lufia1SNES/ or Lufia2SNES/ fixtures absent\n");
    return 3;
  }

  int l1Count = 0;
  int l2Count = 0;
  bool verifiedPlayback = false;
  NoteBindingAudit bindingAudit;
  std::string bindingAuditL1Witness;
  std::size_t bindingAuditSongs = 0;

  for (const auto& entry : fs::directory_iterator(l1Dir)) {
    if (entry.path().extension() != ".spc") continue;
    const auto bytes = readFileBytes(entry.path());
    const auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
    if (!dec.ok() || dec.value.version != akseq::codec::snes::LufiaVersion::Lufia1) {
      std::fprintf(stderr, "L1 decode failed on %s: %s\n", entry.path().string().c_str(),
                   dec.error.detail.c_str());
      return 1;
    }
    akseq::play::LufiaBankMaps maps;
    std::string detail;
    const auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps, &detail);
    if (!bank || bank->articulations.empty()) {
      std::fprintf(stderr, "L1 bank failed on %s: %s\n", entry.path().string().c_str(),
                   detail.c_str());
      return 1;
    }
    akseq::codec::snes::LufiaTargetOptions opt;
    opt.version = dec.value.version;
    opt.programMap = &maps.programMap;
    // THE SHELL'S OWN BRIDGE SHAPE: `MainWindow` hands the bridge the percussion table and the row map (the
    // kit's program/pan pair per note), so the audit below must see the same conversion the piano roll draws.
    opt.percussion = &dec.value.percussion;
    opt.percRow = &maps.percRow;
    opt.loopStartTick = dec.value.loopStartTick;
    opt.loopEndTick = dec.value.loopEndTick;
    opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
    const auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
    if (bridged.sequence.tracks.size() != 8) return 1;
    auditNoteBindings(dec.value.sequence, bridged.sequence, entry.path().filename().string(),
                      &bindingAudit);
    ++bindingAuditSongs;
    if (!verifiedPlayback) {
      akseq::play::PlayerOptions pOpts;
      pOpts.bank = bank;
      akseq::play::Player player(bridged.sequence, pOpts);
      std::vector<std::int16_t> pcm(44100 * 2, 0);
      player.render(pcm.data(), 44100);
      double energy = 0.0;
      for (std::int16_t s : pcm) energy += static_cast<double>(s) * s;
      if (energy <= 0.0) {
        std::fprintf(stderr, "L1 playback produced silence on %s\n", entry.path().string().c_str());
        return 1;
      }
      verifiedPlayback = true;
    }
    ++l1Count;
  }

  for (const auto& entry : fs::directory_iterator(l2Dir)) {
    if (entry.path().extension() != ".spc") continue;
    const auto bytes = readFileBytes(entry.path());
    const auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
    if (!dec.ok() || dec.value.version != akseq::codec::snes::LufiaVersion::Lufia2) {
      std::fprintf(stderr, "L2 decode failed on %s: %s\n", entry.path().string().c_str(),
                   dec.error.detail.c_str());
      return 1;
    }
    akseq::play::LufiaBankMaps maps;
    std::string detail;
    const auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps, &detail);
    if (!bank || bank->articulations.empty()) {
      std::fprintf(stderr, "L2 bank failed on %s: %s\n", entry.path().string().c_str(),
                   detail.c_str());
      return 1;
    }
    akseq::codec::snes::LufiaTargetOptions opt;
    opt.version = dec.value.version;
    opt.programMap = &maps.programMap;
    opt.percussion = &dec.value.percussion;
    opt.percRow = &maps.percRow;
    opt.loopStartTick = dec.value.loopStartTick;
    opt.loopEndTick = dec.value.loopEndTick;
    opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
    const auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
    if (bridged.sequence.tracks.size() != 8) return 1;
    auditNoteBindings(dec.value.sequence, bridged.sequence, entry.path().filename().string(),
                      &bindingAudit);
    ++bindingAuditSongs;
    ++l2Count;
  }

  if (l1Count != 35 || l2Count != 63) {
    std::fprintf(stderr, "Expected 35 L1 + 63 L2 SPCs, got %d + %d\n", l1Count, l2Count);
    return 1;
  }

  // THE NOTE TOOLS' BINDING, over both corpora. A note the bridge cannot bind is a note the piano roll
  // cannot edit safely: the resolver has nothing to resolve it to and its last resort is the same index.
  if (bindingAudit.unbound != 0 || bindingAudit.boundToNonNote != 0 || bindingAudit.boundToOtherKey != 0 ||
      bindingAudit.rollNotes == 0) {
    std::fprintf(stderr,
                 "FAIL: the bridged Notes do not bind to the landed model (%zu songs, %zu roll notes, "
                 "unbound=%zu -> non-note=%zu -> other key=%zu)\n  first: %s\n",
                 bindingAuditSongs, bindingAudit.rollNotes, bindingAudit.unbound,
                 bindingAudit.boundToNonNote, bindingAudit.boundToOtherKey,
                 bindingAudit.firstWitness.c_str());
    return 1;
  }
  std::printf("PASS: every bridged Note binds to its landed model note (%zu songs, %zu roll notes, 0 unbound; "
              "%zu note(s) where the same-index fallback would edit another note)\n",
              bindingAuditSongs, bindingAudit.rollNotes, bindingAudit.sameIndexEditsADifferentNote);

  // Output target, S-DSP hardware flag, and targetEffectCapabilities checks.
  if (akseq::config::preferredOutputTargetForSource("lufia1") != "lufia1" ||
      akseq::config::preferredOutputTargetForSource("lufia2") != "lufia2" ||
      !akseq::config::isSdspHardwareVersion(akseq::config::AkaoVersion::LufiaSnes)) {
    std::fprintf(stderr, "FAIL: lufia1/lufia2 preferredOutputTargetForSource or isSdspHardwareVersion\n");
    return 1;
  }
  const auto* capL1 = akseq::config::targetEffectCapabilities("lufia1");
  const auto* capL2 = akseq::config::targetEffectCapabilities("lufia2");
  if (capL1 == nullptr || capL2 == nullptr) {
    std::fprintf(stderr, "FAIL: lufia1/lufia2 targetEffectCapabilities missing\n");
    return 1;
  }

  // Verify 0xC8/0xC9 loop encoding (raw={1}, never 0 = 256 passes) and drumkit + echo cues on L1 & L2.
  {
    fs::path sampleL1;
    for (const auto& e : fs::directory_iterator(l1Dir)) {
      if (e.path().extension() == ".spc") {
        sampleL1 = e.path();
        break;
      }
    }
    if (!sampleL1.empty()) {
      const auto bytes = readFileBytes(sampleL1);
      auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
      if (!dec.ok() || dec.value.percussion.empty()) {
        std::fprintf(stderr, "FAIL: L1 percussion table empty\n");
        return 1;
      }
      akseq::play::LufiaBankMaps maps;
      auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps);
      if (!bank || bank->empty() || maps.percRow.size() != dec.value.percussion.size()) {
        std::fprintf(stderr, "FAIL: L1 percRow mismatch\n");
        return 1;
      }
      akseq::codec::snes::LufiaTargetOptions opt;
      opt.version = dec.value.version;
      opt.programMap = &maps.programMap;
      opt.percussion = &dec.value.percussion;
      opt.percRow = &maps.percRow;
      opt.loopStartTick = dec.value.loopStartTick;
      opt.loopEndTick = dec.value.loopEndTick;
      opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
      auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
      for (const auto& tr : bridged.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.opcode == 0xC9 && (ev.operandBytes == 0 || ev.raw[0] != 1)) {
            std::fprintf(stderr, "FAIL: 0xC9 loop_end emitted with raw[0] != 1 (256x loop bug)\n");
            return 1;
          }
        }
      }
    }
  }

  // Verify L2 song BRR decoding (overlapping DIR slots 0x20+) and 0xFF echo cues on 101 Time of Judgement.spc.
  {
    const fs::path l2Sample = l2Dir / "101 Time of Judgement.spc";
    if (fs::exists(l2Sample)) {
      const auto bytes = readFileBytes(l2Sample);
      auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
      if (!dec.ok()) {
        std::fprintf(stderr, "FAIL: decodeLufiaSpc failed for 101 Time of Judgement.spc\n");
        return 1;
      }
      akseq::play::LufiaBankMaps maps;
      auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps);
      if (!bank || bank->empty()) {
        std::fprintf(stderr, "FAIL: buildLufiaSpcBankForImport failed for 101 Time of Judgement.spc\n");
        return 1;
      }
      for (int p = 0x20; p <= 0x23; ++p) {
        if (maps.programMap[p] < 0) {
          std::fprintf(stderr, "FAIL: L2 song program 0x%02X unmapped (overlapping DIR truncation)\n", p);
          return 1;
        }
      }
      akseq::codec::snes::LufiaTargetOptions opt;
      opt.version = dec.value.version;
      opt.programMap = &maps.programMap;
      opt.percussion = &dec.value.percussion;
      opt.percRow = &maps.percRow;
      opt.loopStartTick = dec.value.loopStartTick;
      opt.loopEndTick = dec.value.loopEndTick;
      opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
      auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
      bool sawReverbOn = false;
      for (const auto& tr : bridged.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.opcode == 0xC2) sawReverbOn = true;
        }
      }
      if (!bridged.sequence.snesEcho.enabled || !sawReverbOn) {
        std::fprintf(stderr, "FAIL: L2 0xFF echo state/0xC2 cues missing (enabled=%d sawReverbOn=%d)\n",
                     bridged.sequence.snesEcho.enabled ? 1 : 0, sawReverbOn ? 1 : 0);
        return 1;
      }
    }
  }

  // Verify USA + Japan ROM loading when fixture ROMs are present.
  const std::pair<fs::path, akseq::codec::snes::LufiaVersion> roms[] = {
      {l1Dir / "Lufia & the Fortress of Doom (USA).sfc", akseq::codec::snes::LufiaVersion::Lufia1},
      {l1Dir / "Estpolis Denki (Japan).sfc", akseq::codec::snes::LufiaVersion::Lufia1},
      {l2Dir / "Lufia II - Rise of the Sinistrals (USA).sfc", akseq::codec::snes::LufiaVersion::Lufia2},
      {l2Dir / "Estpolis Denki II (Japan).sfc", akseq::codec::snes::LufiaVersion::Lufia2},
  };
  int romsChecked = 0;
  for (const auto& [path, expectedVer] : roms) {
    if (!fs::exists(path)) continue;
    const auto rom = readFileBytes(path);
    const auto info = akseq::codec::snes::probeLufiaRom(rom);
    if (info.version != expectedVer) {
      std::fprintf(stderr, "FAIL: probeLufiaRom failed for %s\n", path.string().c_str());
      return 1;
    }
    const auto songs = akseq::codec::snes::listLufiaRomSongs(rom);
    if (!songs.ok() || songs->empty()) {
      std::fprintf(stderr, "FAIL: listLufiaRomSongs failed for %s\n", path.string().c_str());
      return 1;
    }
    const auto spc = akseq::codec::snes::buildLufiaSpcFromRom(rom, (*songs)[0].index);
    if (!spc.ok()) {
      std::fprintf(stderr, "FAIL: buildLufiaSpcFromRom failed for %s: %s\n",
                   path.string().c_str(), spc.error.detail.c_str());
      return 1;
    }
    const auto dec = akseq::codec::snes::decodeLufiaSpc(*spc);
    if (!dec.ok()) {
      std::fprintf(stderr, "FAIL: decodeLufiaSpc on synthesized ROM SPC failed for %s\n",
                   path.string().c_str());
      return 1;
    }
    akseq::play::LufiaBankMaps maps;
    auto bank = akseq::play::buildLufiaSpcBankForImport(*spc, dec.value, &maps);
    if (!bank || bank->empty()) {
      std::fprintf(stderr, "FAIL: buildLufiaSpcBankForImport on synthesized ROM SPC failed for %s\n",
                   path.string().c_str());
      return 1;
    }
    // ---- THE ROM ROUTE'S SYNTHETIC IMAGE HAS NO DRIVER STATE (the 2026-11-12 "Lufia 1 is now silent") -----
    //
    // `buildLufiaSpcFromRom` assembles ARAM from the cartridge but never runs the driver's init, so the echo
    // shadow block ($039x / $08Cx) is all zero in the image. A decoder that trusted it read MVOL 0 and the
    // Player's dry gain (MVOL/127) turned the whole song SILENT on the ROM route. The decode must fall back to
    // the drivers' song-start constants and the render must be audible.
    {
      const std::uint8_t expectedMvol = expectedVer == akseq::codec::snes::LufiaVersion::Lufia1
                                            ? std::uint8_t{0x48}
                                            : std::uint8_t{0x70};
      if (dec.value.sequence.snesEcho.mainVolume != expectedMvol ||
          dec.value.sequence.snesEcho.source.find("synthesized image") == std::string::npos) {
        std::fprintf(stderr,
                     "FAIL: ROM-route synthesized image did not take the song-start echo constants for %s "
                     "(mvol=%u expected %u, source='%s')\n",
                     path.string().c_str(), dec.value.sequence.snesEcho.mainVolume, expectedMvol,
                     dec.value.sequence.snesEcho.source.c_str());
        return 1;
      }
      akseq::codec::snes::LufiaTargetOptions opt;
      opt.version = dec.value.version;
      opt.programMap = &maps.programMap;
      opt.percussion = &dec.value.percussion;
      opt.percRow = &maps.percRow;
      opt.loopStartTick = dec.value.loopStartTick;
      opt.loopEndTick = dec.value.loopEndTick;
      opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
      const auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
      akseq::play::PlayerOptions pOpts;
      pOpts.bank = bank;
      pOpts.snesEchoFromModel = true;
      akseq::play::Player player(bridged.sequence, pOpts);
      std::vector<std::int16_t> pcm(44100 * 2, 0);
      player.render(pcm.data(), 44100);
      double energy = 0.0;
      int peak = 0;
      for (std::int16_t sample : pcm) {
        energy += static_cast<double>(sample) * sample;
        peak = std::max<int>(peak, sample < 0 ? -sample : sample);
      }
      if (energy <= 0.0 || peak == 0) {
        std::fprintf(stderr, "FAIL: ROM-route render is SILENT for %s (the synthesized-image regression)\n",
                     path.string().c_str());
        return 1;
      }
    }
    const auto sfx = akseq::codec::snes::listLufiaRomSoundEffects(rom);
    if (!sfx.ok() || sfx->empty()) {
      std::fprintf(stderr, "FAIL: listLufiaRomSoundEffects failed for %s\n", path.string().c_str());
      return 1;
    }
    const auto sfxSpc = akseq::codec::snes::buildLufiaSfxSpcFromRom(rom, (*sfx)[0].index);
    if (!sfxSpc.ok()) {
      std::fprintf(stderr, "FAIL: buildLufiaSfxSpcFromRom failed for %s: %s\n",
                   path.string().c_str(), sfxSpc.error.detail.c_str());
      return 1;
    }
    const auto sfxDec = akseq::codec::snes::decodeLufiaSpc(*sfxSpc);
    if (!sfxDec.ok() || sfxDec.value.sequence.tracks[0].events.empty() ||
        sfxDec.value.sequence.tracks[0].endTick == 0) {
      std::fprintf(stderr, "FAIL: decodeLufiaSpc on synthesized ROM SFX failed/empty for %s: %s\n",
                   path.string().c_str(), sfxDec.error.detail.c_str());
      return 1;
    }
    ++romsChecked;
  }

  // ---- THE ROM ROUTE'S SAMPLE UPLOAD KEEPS THE KIT (2026-11-17, "crash cymbals aren't playing") ----------
  //
  // MEASURED across all 35 Lufia 1 snapshots: the game uploads samples 0..15 and then 48..63 (DIR 0 = $6200,
  // slot 15 = $A04A, slot 48 = $A052, slot 63 = $E7E4; the two sums are 15954 + 18330 = 34284, byte-exact on
  // every snapshot). The old synthesised-image loader walked slots 0..63 in order and filled ARAM by slot 53
  // (cursor $FF71, sample 54 needs 2286 more), so the kit's SRCN 54 and 56..61 never loaded. Journey's End's
  // kit rows 0 and 1 (notes 49 and 55) then mapped to -1 and the user's crash cymbal sample was absent from
  // the bank. This pins the music bank on the cartridge that exhibits it: every kit row maps, note 36's row
  // is SRCN 48, and every program the song selects has a row.
  {
    const fs::path romPath = l1Dir / "Lufia & the Fortress of Doom (USA).sfc";
    if (fs::exists(romPath)) {
      const auto rom = readFileBytes(romPath);
      const auto image = akseq::codec::snes::buildLufiaSpcFromRom(rom, 12);  // "ENDING" = Journey's End
      if (!image.ok()) {
        std::fprintf(stderr, "FAIL: Journey's End ROM image: %s\n", image.error.detail.c_str());
        return 1;
      }
      const auto dec = akseq::codec::snes::decodeLufiaSpc(*image);
      if (!dec.ok()) {
        std::fprintf(stderr, "FAIL: Journey's End ROM decode: %s\n", dec.error.detail.c_str());
        return 1;
      }
      akseq::play::LufiaBankMaps maps;
      const auto bank = akseq::play::buildLufiaSpcBankForImport(*image, dec.value, &maps);
      if (!bank) {
        std::fprintf(stderr, "FAIL: Journey's End ROM bank refused\n");
        return 1;
      }
      int missingKit = 0;
      for (const std::int16_t row : maps.percRow) {
        if (row < 0) ++missingKit;
      }
      bool crashMapped = false;
      for (std::size_t k = 0; k < dec.value.percussion.size(); ++k) {
        const auto& p = dec.value.percussion[k];
        if (p.note != 36 || maps.percRow[k] < 0) continue;
        const auto& row = bank->articulations[static_cast<std::size_t>(maps.percRow[k])];
        crashMapped = row.sourceDirSlot == 48;  // the kit's crash SRCN on every Lufia 1 snapshot
      }
      std::vector<int> missingPrograms;
      for (const auto& track : dec.value.sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.mnemonic != nullptr && std::string_view(event.mnemonic) == "prog" &&
              event.operand >= 0) {
            const int prog = static_cast<int>(event.operand) & 0x3F;
            if (prog < static_cast<int>(maps.programMap.size()) && maps.programMap[prog] < 0) {
              missingPrograms.push_back(prog);
            }
          }
        }
      }
      if (missingKit != 0 || !crashMapped || !missingPrograms.empty()) {
        std::fprintf(stderr,
                     "FAIL: the ROM sample upload dropped the kit (kit rows missing=%d, note 36 -> SRCN 48=%d, "
                     "referenced programs missing=%zu)\n",
                     missingKit, crashMapped ? 1 : 0, missingPrograms.size());
        return 1;
      }
      std::printf(
          "PASS: the ROM sample upload keeps the kit (11/11 rows, note 36 -> SRCN 48, every referenced program "
          "mapped)\n");
    }
  }

  // Verify $F6 pitch bend emits 0xC0 Transpose and preserves ties on held notes.
  {
    akseq::codec::akao::Sequence seq;
    seq.driver = akseq::codec::akao::SourceDriver::LufiaSnes;
    seq.ppqn = 48;
    seq.tracks.resize(1);
    akseq::codec::akao::Event n;
    n.opcode = 0x3C;
    n.operandBytes = 3;
    n.raw = {12, 24, 0x7F};
    n.duration = 12;
    seq.tracks[0].events.push_back(n);
    akseq::codec::akao::Event bend;
    bend.tick = 12;
    bend.opcode = 0xF6;
    bend.operandBytes = 2;
    bend.raw = {12, 0x90, 0};
    bend.duration = 12;
    seq.tracks[0].events.push_back(bend);
    akseq::codec::akao::Event end;
    end.tick = 24;
    end.opcode = 0xFE;
    seq.tracks[0].events.push_back(end);

    akseq::codec::snes::LufiaTargetOptions opt;
    opt.version = akseq::codec::snes::LufiaVersion::Lufia2;
    const auto bridged = akseq::codec::snes::lufiaToAkao(seq, opt);
    bool sawTranspose = false;
    bool sawTie = false;
    for (const auto& ev : bridged.sequence.tracks[0].events) {
      if (ev.opcode == 0xC0) sawTranspose = true;
      if (ev.category == akseq::codec::akao::Category::Tie) sawTie = true;
    }
    if (!sawTranspose || !sawTie) {
      std::fprintf(stderr, "FAIL: $F6 pitch bend missing 0xC0 (%d) or tie (%d)\n",
                   sawTranspose ? 1 : 0, sawTie ? 1 : 0);
      return 1;
    }
  }

  // Verify L1 18 Battle #2.spc multi-section $FB/$FC loops, one-shot playlist transpose, and no false 0xA4 octaves.
  {
    const fs::path b2 = l1Dir / "18 Battle #2.spc";
    if (fs::exists(b2)) {
      const auto bytes = readFileBytes(b2);
      auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
      if (!dec.ok() || dec.value.loopStartTick != 384 || dec.value.loopEndTick != 9600) {
        std::fprintf(stderr, "FAIL: 18 Battle #2.spc loop range [%d, %d] != [384, 9600]\n",
                     dec.value.loopStartTick, dec.value.loopEndTick);
        return 1;
      }
      for (std::size_t t = 0; t < dec.value.sequence.tracks.size(); ++t) {
        // $F7 operand 0 is `dur` (the track wait counter $30+X / $1D+X); all eight tracks align to endTick == 9600
        // (including tracks 1/3/4/5 which carry `F7 C0 xx` = 192 ticks before branching into $FB/$FC).
        std::printf("  18 Battle #2.spc track %zu endTick %d\n", t, dec.value.sequence.tracks[t].endTick);
        if (dec.value.sequence.tracks[t].endTick != 9600) {
          std::fprintf(stderr, "FAIL: 18 Battle #2.spc track %zu endTick %d != 9600\n",
                       t, dec.value.sequence.tracks[t].endTick);
          return 1;
        }
      }
      akseq::codec::snes::LufiaTargetOptions opt;
      opt.version = dec.value.version;
      opt.loopStartTick = dec.value.loopStartTick;
      opt.loopEndTick = dec.value.loopEndTick;
      opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
      const auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
      for (const auto& tr : bridged.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.opcode == 0xA4) {
            std::fprintf(stderr, "FAIL: 18 Battle #2.spc emitted false 0xA4 octave/PitchSlide\n");
            return 1;
          }
        }
      }
    }
  }

  // ---- ECHO STATE COMES FROM THE DRIVER'S ARAM SHADOWS, NOT THE CAPTURED S-DSP BLOCK (2026-11-12) -------
  //
  // A Lufia snapshot is taken as the song starts, so its captured EON/EVOL registers are the pre-service
  // zeroes and the captured EFB may belong to the previous song. The driver installs its own echo state from
  // ARAM shadows within a few Timer-1 ticks. Decoding the captured DSP block therefore dropped the echo
  // entirely (the user's "echo is missing on Lufia 1" and "Lufia 2's driver settings").
  {
    const fs::path je = l1Dir / "35 Journey's End.spc";
    if (fs::exists(je)) {
      const auto bytes = readFileBytes(je);
      auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
      if (!dec.ok()) {
        std::fprintf(stderr, "FAIL: decodeLufiaSpc failed for 35 Journey's End.spc\n");
        return 1;
      }
      const auto& echo = dec.value.sequence.snesEcho;
      // L1 song-start constants ($1664-$16C2): EDL 4, EFB 0x30, FIR preset 3, EVOL 0x40/0x40, MVOL 0x48.
      // EON = 0xFF minus the $1F99 bit of every header entry whose bit 7 is set: tracks 5/6 (percussion,
      // entries 0x85/0x86) and track 7 (disabled 0xFF) -> 0x1F.
      if (!echo.present || !echo.enabled || echo.delay != 4 || echo.feedback != 0x30 ||
          echo.volume != 0x40 || echo.mainVolume != 0x48 || echo.routingMask != 0x1F ||
          echo.fir[0] != 0x34 || echo.fir[1] != 0x33 || echo.fir[7] != 0xEB) {
        std::fprintf(stderr,
                     "FAIL: Journey's End echo state from shadows did not match the L1 init law "
                     "(present=%d enabled=%d edl=%u efb=%u evl=%u mvol=%u eon=0x%02X fir=%02X %02X .. %02X)\n",
                     echo.present ? 1 : 0, echo.enabled ? 1 : 0, echo.delay, echo.feedback,
                     echo.volume, echo.mainVolume, echo.routingMask, echo.fir[0], echo.fir[1],
                     echo.fir[7]);
        return 1;
      }
      akseq::play::LufiaBankMaps maps;
      auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps);
      akseq::codec::snes::LufiaTargetOptions opt;
      opt.version = dec.value.version;
      opt.programMap = &maps.programMap;
      opt.percussion = &dec.value.percussion;
      opt.percRow = &maps.percRow;
      opt.loopStartTick = dec.value.loopStartTick;
      opt.loopEndTick = dec.value.loopEndTick;
      opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
      const auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
      int reverbOnAtZero = 0;
      for (const auto& tr : bridged.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.opcode == 0xC2 && ev.tick == 0) ++reverbOnAtZero;
        }
      }
      if (bridged.sequence.snesEcho.routingMask != 0x1F ||
          bridged.sequence.snesEcho.volume != 0x40 || reverbOnAtZero != 5) {
        std::fprintf(stderr,
                     "FAIL: bridged L1 echo routing/volume/cues wrong (routing=0x%02X vol=%u reverbOn@0=%d)\n",
                     bridged.sequence.snesEcho.routingMask, bridged.sequence.snesEcho.volume,
                     reverbOnAtZero);
        return 1;
      }

      // ---- LUFIA 1 PERCUSSION MISSES ARE SILENT ON HARDWARE, NOT A MELODIC PROGRAM ---------------------
      //
      // The L1 handler ($1995-$19BE) RETs before KON when the note is not in the table; Journey's End's
      // 0x3C notes are the corpus example. The old bridge played them with the last melodic program, which is
      // the user's "wrong samples are playing on some crash cymbal samples".
      std::size_t unmatchedSourceNotes = 0;
      std::size_t bridgedNoteOnKey60 = 0;
      std::size_t bridgedOtherNotes = 0;
      for (std::size_t t = 0; t < dec.value.sequence.tracks.size(); ++t) {
        const bool perc = dec.value.sequence.tracks[t].voiceKind ==
                          akseq::codec::akao::VoiceKind::Percussion;
        if (!perc) continue;
        for (const auto& ev : dec.value.sequence.tracks[t].events) {
          if (ev.category == akseq::codec::akao::Category::Note && ev.key == 0x3C) {
            ++unmatchedSourceNotes;
          }
        }
        if (t >= bridged.sequence.tracks.size()) continue;
        for (const auto& ev : bridged.sequence.tracks[t].events) {
          if (ev.category != akseq::codec::akao::Category::Note) continue;
          if (ev.key == 0x3C) {
            ++bridgedNoteOnKey60;
          } else {
            ++bridgedOtherNotes;
          }
        }
      }
      if (unmatchedSourceNotes != 39 || bridgedNoteOnKey60 != 0 || bridgedOtherNotes == 0) {
        std::fprintf(stderr,
                     "FAIL: Journey's End percussion misses should be silent (source 0x3C=%zu, bridged "
                     "key60=%zu, other notes=%zu)\n",
                     unmatchedSourceNotes, bridgedNoteOnKey60, bridgedOtherNotes);
        return 1;
      }
    }
  }

  // ---- LUFIA 2 DRIVER SETTINGS: header EDL, EFB from the song's $FF 01, EVOL = arg*MVOL/128 -------------
  {
    const fs::path l2song = l2Dir / "103 Start of the Journey.spc";
    if (fs::exists(l2song)) {
      const auto bytes = readFileBytes(l2song);
      auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
      if (!dec.ok()) {
        std::fprintf(stderr, "FAIL: decodeLufiaSpc failed for 103 Start of the Journey.spc\n");
        return 1;
      }
      const std::uint8_t headerEdl =
          bytes.size() >= 0x100 + 0x441A ? static_cast<std::uint8_t>(bytes[0x100 + 0x4419] & 0x0F)
                                         : 0xFF;
      const auto& echo = dec.value.sequence.snesEcho;
      if (!echo.present || !echo.enabled || echo.delay != headerEdl || echo.mainVolume != 0x70 ||
          echo.fir[0] != 0x7F || echo.fir[1] != 0x00) {
        std::fprintf(stderr,
                     "FAIL: L2 103 driver echo settings wrong (present=%d enabled=%d edl=%u header=%u "
                     "mvol=%u fir=%02X %02X)\n",
                     echo.present ? 1 : 0, echo.enabled ? 1 : 0, echo.delay, headerEdl,
                     echo.mainVolume, echo.fir[0], echo.fir[1]);
        return 1;
      }
      akseq::play::LufiaBankMaps maps;
      auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps);
      akseq::codec::snes::LufiaTargetOptions opt;
      opt.version = dec.value.version;
      opt.programMap = &maps.programMap;
      opt.percussion = &dec.value.percussion;
      opt.percRow = &maps.percRow;
      opt.loopStartTick = dec.value.loopStartTick;
      opt.loopEndTick = dec.value.loopEndTick;
      opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
      const auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
      // 103's stream opens with `FF 01 68` (EFB 0x68) and `FF 0D 1C` (EVOL base (28*0x70)>>7 = 24);
      // six tracks turn their EON bit on with `FF 03`, so routing is 0x3F.
      if (bridged.sequence.snesEcho.feedback != 0x68 || bridged.sequence.snesEcho.volume != 24 ||
          bridged.sequence.snesEcho.routingMask != 0x3F) {
        std::fprintf(stderr,
                     "FAIL: bridged L2 echo from stream commands wrong (efb=0x%02X vol=%u routing=0x%02X)\n",
                     bridged.sequence.snesEcho.feedback, bridged.sequence.snesEcho.volume,
                     bridged.sequence.snesEcho.routingMask);
        return 1;
      }
      // Verify hub projection carries the same stream echo state and $F7 prog = raw[1] (`F7 C0 20` -> 0x20).
      akseq::hub::LufiaProjectionOptions hubOpt;
      hubOpt.driverId = "lufia2";
      const auto proj = akseq::hub::projectLufiaSequence(dec.value.sequence, bank.get(), hubOpt);
      if (!proj.projected || !proj.score.echo.has_value() ||
          proj.score.echo->feedbackSigned != 0x68 || proj.score.echo->routingMask != 0x3F ||
          proj.score.echo->volume <= 0.1 || proj.score.tracks.empty() ||
          proj.score.tracks[0].programs.empty() || proj.score.tracks[0].programs[0].program != 0x20 ||
          proj.score.tracks[0].programs[0].tick != 0) {
        std::fprintf(stderr, "FAIL: hub projection for L2 103 missed stream echo or $F7 raw[1]=0x20\n");
        return 1;
      }
    }
  }

  // ---- 27 UNDERGROUND MARKET.SPC: THE WHOLE DRIVER IMAGE IS RELOCATED -0x12 (docs/183) -------------------
  //
  // Its $1Fxx driver tables live 0x12 bytes lower while the instrument table at $6100 and the driver's RAM
  // variables stay put. Before this was detected the snapshot decoded another table's bytes as the
  // percussion entries, so its drums did not play.
  {
    const fs::path um = l1Dir / "27 Underground Market.spc";
    if (fs::exists(um)) {
      const auto bytes = readFileBytes(um);
      auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
      if (!dec.ok()) {
        std::fprintf(stderr, "FAIL: decodeLufiaSpc failed for 27 Underground Market.spc\n");
        return 1;
      }
      const auto& probe = dec.value.probe;
      if (probe.driverShift != -0x12 || probe.percTableAram != 0x1F50 ||
          probe.instrTableAram != 0x6100 || probe.firPresetTableAram != 0x1F13) {
        std::fprintf(stderr,
                     "FAIL: 27 Underground Market relocation not detected (shift=%d perc=0x%04X "
                     "instr=0x%04X fir=0x%04X)\n",
                     static_cast<int>(probe.driverShift), probe.percTableAram, probe.instrTableAram,
                     probe.firPresetTableAram);
        return 1;
      }
      // The relocated table's first entry must be the same drum the normal table starts with.
      if (dec.value.percussion.empty() || dec.value.percussion[0].note != 0x31 ||
          dec.value.percussion[0].prog != 0x36 || !dec.value.percussion[0].valid) {
        std::fprintf(stderr, "FAIL: 27 Underground Market percussion table not decoded from $1F50\n");
        return 1;
      }
      akseq::play::LufiaBankMaps maps;
      auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps);
      if (!bank || bank->empty() || maps.percRow.empty() || maps.percRow[0] < 0 ||
          maps.programMap[0] < 0) {
        std::fprintf(stderr, "FAIL: 27 Underground Market bank/percussion mapping failed\n");
        return 1;
      }
    }
  }

  // ---- SOURCE-BYTE DOCUMENTS ARE EDITABLE BY THE EFFECT RACK'S GESTURES (2026-11-20 input-driver audit) ----
  //
  // `MainWindow::applyRackNodeEdit` - the effect rack's node drags / value edits / deletes - calls the four
  // control-event primitives directly. The 2026-11-12 round made those primitives REFUSE every source-byte
  // document ("this document is written in its source driver's own bytes..."), which stopped the corruption but
  // left every imported song's effects read-only and leaked the sentence into the status bar. docs/158 §158.8
  // is the owner's ruling that decide it: imported music is always editable as the output music, and the
  // decoded model is the editable document. The primitives now DISPATCH: an AKAO document keeps the AKAO byte
  // editor, and every source-byte document edits its model's own tick/operand/event list. This check pins both
  // halves: the gestures WORK on a source document, they touch only the model, and the old sentence is gone.
  {
    using akseq::codec::akao::Category;
    using akseq::codec::akao::Event;
    using akseq::codec::akao::Sequence;
    using akseq::codec::akao::SourceDriver;
    const auto makeSequence = [](SourceDriver driver) {
      Sequence seq;
      seq.driver = driver;
      seq.ppqn = 48;
      seq.length = 8192;
      seq.size = 8192 - 0x10;
      seq.tracks.resize(1);
      Event first;
      first.offset = 0x20;
      first.opcode = 0xA3;  // the byte the RACK says (the model may interpret it as its own command)
      first.operandBytes = 1;
      first.raw = {64, 0, 0};
      first.category = Category::Control;
      first.mnemonic = "Volume";
      first.tick = 0;
      Event note;
      note.offset = 0x21;
      note.opcode = 0x60;  // a Lufia long-note byte is the key itself; N-SPC/Suzuki have their own shapes
      note.category = Category::Note;
      note.mnemonic = "note";
      note.key = 60;
      note.tick = 48;
      note.duration = 48;
      note.deltaTime = 48;
      seq.tracks[0].events.push_back(first);
      seq.tracks[0].events.push_back(note);
      return seq;
    };
    const std::uint8_t operands[1] = {9};
    const auto mentionsOldRefusal = [](const auto& result) {
      return !result.ok() && result.error.detail.find("source driver's own bytes") != std::string::npos;
    };
    for (const SourceDriver source : {SourceDriver::LufiaSnes, SourceDriver::NinSnes,
                                      SourceDriver::SuzukiSnes, SourceDriver::Nes}) {
      Sequence seq = makeSequence(source);
      std::vector<akseq::edit::Shift> shifts;
      // THE VALUE EDIT: the model's own operand byte changes; the event does not move.
      const auto set = akseq::edit::setControlEventOperand(seq, 0, 0x20, 0, 42);
      if (!set.ok() || mentionsOldRefusal(set) || seq.tracks[0].events[0].raw[0] != 42) {
        std::fprintf(stderr, "FAIL: setControlEventOperand did not edit a source-byte document (driver=%d)\n",
                     static_cast<int>(source));
        return 1;
      }
      // THE MOVE: the event's model tick changes and nothing else does.
      const auto move = akseq::edit::moveControlEventToTick(seq, 0, 0x20, 24);
      if (!move.ok() || mentionsOldRefusal(move) || seq.tracks[0].events[0].tick != 24) {
        std::fprintf(stderr, "FAIL: moveControlEventToTick did not move a source-byte document (driver=%d)\n",
                     static_cast<int>(source));
        return 1;
      }
      // THE DELETE: the event is removed from the model.
      const auto drop = akseq::edit::deleteControlEvent(seq, 0, 0x20, &shifts);
      if (!drop.ok() || mentionsOldRefusal(drop) || seq.tracks[0].events.size() != 1) {
        std::fprintf(stderr, "FAIL: deleteControlEvent did not remove a source-byte command (driver=%d)\n",
                     static_cast<int>(source));
        return 1;
      }
      // THE INSERT: mapped onto the dialect's own volume command where the dialect has one (N-SPC/Suzuki), and
      // refused BY NAME - never with the old sentence - where it does not yet (Lufia/NES).
      Sequence insertable = makeSequence(source);
      const auto insert = akseq::edit::insertControlEventBytes(insertable, 0, 0, 0xA3, operands, "Volume",
                                                               &shifts);
      if (mentionsOldRefusal(insert)) {
        std::fprintf(stderr, "FAIL: the retired source-byte refusal is still produced (driver=%d)\n",
                     static_cast<int>(source));
        return 1;
      }
      if (source == SourceDriver::NinSnes || source == SourceDriver::SuzukiSnes) {
        if (!insert.ok()) {
          std::fprintf(stderr, "FAIL: a volume command could not be added to a dialect that has one (driver=%d): %s\n",
                       static_cast<int>(source), insert.error.detail.c_str());
          return 1;
        }
      } else if (insert.ok() || insert.error.detail.empty()) {
        std::fprintf(stderr, "FAIL: an unsupported dialect insert answered without a named reason (driver=%d)\n",
                     static_cast<int>(source));
        return 1;
      }
      // THE NOTE GESTURES, INCLUDING THE ONE THE OWNER HIT: a pitch drag that crosses an octave used to route
      // into `insertControlEventBytes` and surface the refusal as "cannot move: ...". It is a model-field edit
      // now, for every source family.
      Sequence notes = makeSequence(source);
      std::vector<akseq::edit::Shift> noteShifts;
      const auto key = akseq::edit::setNoteKeyAcrossOctaves(notes, 0, 1, 72, &noteShifts);
      if (key.ok()) {
        if (notes.tracks[0].events[1].key != 72) {
          std::fprintf(stderr, "FAIL: the key edit reported success without setting the key (driver=%d)\n",
                       static_cast<int>(source));
          return 1;
        }
      } else if (mentionsOldRefusal(key)) {
        std::fprintf(stderr, "FAIL: a pitch drag still hit the retired refusal (driver=%d)\n",
                     static_cast<int>(source));
        return 1;
      }
    }
    // REGRESSION PIN: the same gestures still work on an AKAO document (the effect rack's own format).
    Sequence akao = makeSequence(SourceDriver::Akao);
    std::vector<akseq::edit::Shift> shifts;
    const auto set = akseq::edit::setControlEventOperand(akao, 0, 0x20, 0, 42);
    if (!set.ok() || akao.tracks[0].events[0].raw[0] != 42) {
      std::fprintf(stderr, "FAIL: setControlEventOperand no longer works on an AKAO document\n");
      return 1;
    }
    const auto insert =
        akseq::edit::insertControlEventBytes(akao, 0, 0, 0xA8, operands, "volume", &shifts);
    if (!insert.ok()) {
      std::fprintf(stderr, "FAIL: insertControlEventBytes no longer works on an AKAO document\n");
      return 1;
    }
    const auto drop = akseq::edit::deleteControlEvent(akao, 0, insert.value.offset, &shifts);
    if (!drop.ok()) {
      std::fprintf(stderr, "FAIL: deleteControlEvent no longer works on an AKAO document\n");
      return 1;
    }
    const auto move = akseq::edit::moveControlEventToTick(akao, 0, 0x20, 0);
    if (!move.ok()) {
      std::fprintf(stderr, "FAIL: moveControlEventToTick no longer works on an AKAO document\n");
      return 1;
    }
  }

  // ---- THE LUFIA WRITER (docs/179, docs/189 189.10.2): the unedited path is the byte-exact native anchor, and an
  // edited landed model re-encodes to a file that decodes back with the same note count and the edit applied, resuming
  // at the MEASURED load-song routine. Both driver versions are exercised on real fixtures.
  {
    using namespace akseq::codec::akao;
    using namespace akseq::codec::snes;
    const std::pair<const char*, const char*> fixtures[] = {
        {AKSEQ_LUFIA1_DIR "/01 Departure.spc", "lufia1"},
        {AKSEQ_LUFIA2_DIR "/101 Time of Judgement.spc", "lufia2"},
    };
    for (const auto& [path, driverId] : fixtures) {
      const std::vector<std::uint8_t> bytes = readFileBytes(path);
      if (bytes.empty()) {
        std::fprintf(stderr, "FAIL: the Lufia writer fixture %s is unreadable\n", path);
        return 1;
      }
      const auto decoded = decodeLufiaSpc(bytes);
      if (!decoded.ok()) {
        std::fprintf(stderr, "FAIL: the Lufia writer fixture does not decode (%s): %s\n", path,
                     decoded.error.detail.c_str());
        return 1;
      }
      // (a) UNEDITED: the export must be the base snapshot byte for byte.
      const auto verbatim = exportLufiaSpc(driverId, decoded.value.sequence, bytes);
      if (!verbatim.ok()) {
        std::fprintf(stderr, "FAIL: %s unedited export failed: %s\n", driverId,
                     verbatim.error.detail.c_str());
        return 1;
      }
      // The snapshot container is kSpcSnapshotSize bytes; a fixture with an ID666 text block has trailing bytes that
      // are not part of the snapshot and are not written by any SPC writer. Compare the SNAPSHOT REGION byte for byte.
      const std::size_t snapshotSize = static_cast<std::size_t>(kSpcSnapshotSize);
      if (verbatim.value.spc.size() != snapshotSize ||
          std::memcmp(verbatim.value.spc.data(), bytes.data(), snapshotSize) != 0) {
        std::fprintf(stderr, "FAIL: %s unedited export is not byte-identical (the native anchor moved)\n",
                     driverId);
        return 1;
      }
      // (b) EDITED: one key up -> re-encode -> decode back: same note count, the edit applied, PC at the loader.
      Sequence edited = decoded.value.sequence;
      std::size_t notesBefore = 0;
      int keyBefore = -1;
      bool touched = false;
      for (auto& track : edited.tracks) {
        for (auto& event : track.events) {
          if (event.category != Category::Note || event.key < 0) continue;
          if (!touched) {
            keyBefore = event.key;
            event.key = event.key < 127 ? event.key + 1 : event.key - 1;
            touched = true;
          }
          ++notesBefore;
        }
      }
      if (!touched) {
        std::fprintf(stderr, "FAIL: %s has no note to edit\n", driverId);
        return 1;
      }
      const auto encoded = exportLufiaSpc(driverId, edited, bytes);
      if (!encoded.ok()) {
        std::fprintf(stderr, "FAIL: %s edited export failed: %s\n", driverId,
                     encoded.error.detail.c_str());
        return 1;
      }
      if (encoded.value.diagnostics.empty()) {
        std::fprintf(stderr, "FAIL: %s edited export names no limits\n", driverId);
        return 1;
      }
      const std::size_t pc = static_cast<std::size_t>(encoded.value.spc[0x25]) |
                             (static_cast<std::size_t>(encoded.value.spc[0x26]) << 8);
      if (pc != decoded.value.probe.loadSongAram) {
        std::fprintf(stderr, "FAIL: %s edited export does not resume at the measured loader ($%04X vs $%04X)\n",
                     driverId, static_cast<unsigned>(pc), decoded.value.probe.loadSongAram);
        return 1;
      }
      const auto reopened = decodeLufiaSpc(encoded.value.spc);
      if (!reopened.ok()) {
        std::fprintf(stderr, "FAIL: %s edited export does not decode back: %s\n", driverId,
                     reopened.error.detail.c_str());
        return 1;
      }
      std::size_t notesAfter = 0;
      int keyAfter = -1;
      for (const auto& track : reopened.value.sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.category != Category::Note) continue;
          if (keyAfter < 0) keyAfter = event.key;
          ++notesAfter;
        }
      }
      if (notesAfter != notesBefore) {
        std::fprintf(stderr, "FAIL: %s edited export changed the note count (%zu vs %zu)\n", driverId,
                     notesAfter, notesBefore);
        return 1;
      }
      if (keyAfter != edited.tracks[0].events[0].key && keyAfter != keyBefore + 1 && keyAfter != keyBefore - 1) {
        std::fprintf(stderr, "FAIL: %s edited export lost the edit (first key %d from %d)\n", driverId,
                     keyAfter, keyBefore);
        return 1;
      }
      std::printf("PASS: %s writer (unedited byte-identical, edited notes %zu->%zu, PC=$%04X)\n", driverId,
                  notesBefore, notesAfter, decoded.value.probe.loadSongAram);
    }
  }

  // ---- THE L2 LFO VIBRATO PROJECTION (fixture-free): the measured laws from four controlled spcplay probes ----
  // rate = operand/8 Hz (16 -> 2.00 Hz, 8 -> 1.00 Hz) and peak-to-peak depth = master*depth/20.9 cents (linear product
  // law, +-5%, named in the report). Tremolo has no hub volume-oscillation lane and is named, not silent.
  {
    using namespace akseq::codec::snes;
    using akseq::codec::akao::Category;
    using akseq::codec::akao::Event;
    using akseq::codec::akao::Sequence;
    using akseq::codec::akao::SourceDriver;
    using akseq::codec::akao::Track;
    Sequence sequence;
    sequence.driver = SourceDriver::LufiaSnes;
    sequence.ppqn = 48;
    Track track;
    const auto control = [](const char* mnemonic, std::uint8_t a, std::uint8_t b) {
      Event event;
      event.category = Category::Control;
      event.mnemonic = mnemonic;
      event.raw = {a, b, 0};
      return event;
    };
    track.events.push_back(control("lfo_depth", 0, 96));    // $F0 master depth
    track.events.push_back(control("vib_depth", 0x16, 64)); // $FF 16 vibrato depth
    track.events.push_back(control("vib_rate", 0x18, 16));  // $FF 18 vibrato rate
    Event note;
    note.category = Category::Note;
    note.mnemonic = "note";
    note.key = 60;
    note.duration = 10;
    note.tick = 0;
    track.events.push_back(note);
    track.endTick = 10;
    sequence.tracks.push_back(track);
    akseq::hub::LufiaProjectionOptions options;
    options.driverId = "lufia2";
    const akseq::hub::LufiaProjectionResult result =
        akseq::hub::projectLufiaSequence(sequence, nullptr, options);
    const bool named = [&result] {
      for (const std::string& line : result.report) {
        if (line.find("vibrato lane point(s) from the L2 LFO") != std::string::npos) return true;
      }
      return false;
    }();
    const bool ok = !result.score.tracks.empty() && !result.score.tracks[0].vibratos.empty() && named &&
                    std::abs(result.score.tracks[0].vibratos.back().rateHz - 2.0) < 1e-9 &&
                    std::abs(result.score.tracks[0].vibratos.back().depthCents - (96.0 * 64.0 / 20.9)) < 1e-9;
    if (!ok) {
      std::fprintf(stderr,
                   "FAIL: the L2 LFO projection is wrong (points=%zu named=%d rate=%.6f depth=%.6f)\n",
                   result.score.tracks.empty() ? 0 : result.score.tracks[0].vibratos.size(), named ? 1 : 0,
                   result.score.tracks.empty() || result.score.tracks[0].vibratos.empty()
                       ? 0.0
                       : result.score.tracks[0].vibratos.back().rateHz,
                   result.score.tracks.empty() || result.score.tracks[0].vibratos.empty()
                       ? 0.0
                       : result.score.tracks[0].vibratos.back().depthCents);
      return 1;
    }
    std::printf("PASS: L2 LFO vibrato projected (rate %.2f Hz, depth %.1f cents p-p, law named)\n",
                result.score.tracks[0].vibratos.back().rateHz,
                result.score.tracks[0].vibratos.back().depthCents);
  }

  // ---- THE $F6 DETUNE FOLD (fixture-free, docs/179 3.2 + lufia_to_akao.cpp case 0xF6) ----
  // The driver's pitch multiplier is `detune/0x80` in ratio (1200*log2(det/128) cents), and detune==0 means +12
  // semitones (2.0x). The hub projection folds that offset into each FOLLOWING note's pitch; the corpus fixtures may
  // carry no `$F6` at all, so this synthetic case is what proves the projection.
  {
    using namespace akseq::codec::snes;
    using akseq::codec::akao::Category;
    using akseq::codec::akao::Event;
    using akseq::codec::akao::Sequence;
    using akseq::codec::akao::SourceDriver;
    using akseq::codec::akao::Track;
    const auto project = [](std::uint8_t detune, double* pitch, bool* named) {
      Sequence sequence;
      sequence.driver = SourceDriver::LufiaSnes;
      sequence.ppqn = 48;
      Track track;
      Event detuneEvent;
      detuneEvent.category = Category::Control;
      detuneEvent.mnemonic = "detune";
      detuneEvent.opcode = 0xF6;
      detuneEvent.raw = {0, detune, 0};
      track.events.push_back(detuneEvent);
      Event note;
      note.category = Category::Note;
      note.mnemonic = "note";
      note.opcode = 60;
      note.key = 60;
      note.duration = 10;
      note.tick = 0;
      note.raw = {10, 10, 100};
      track.events.push_back(note);
      track.endTick = 10;
      sequence.tracks.push_back(track);
      akseq::hub::LufiaProjectionOptions options;
      options.driverId = "lufia2";
      const akseq::hub::LufiaProjectionResult result =
          akseq::hub::projectLufiaSequence(sequence, nullptr, options);
      *pitch = result.score.tracks.empty() || result.score.tracks[0].notes.empty()
                   ? -999.0
                   : result.score.tracks[0].notes[0].pitch;
      *named = false;
      for (const std::string& line : result.report) {
        if (line.find("detune offset folded") != std::string::npos) *named = true;
      }
    };
    double pitch88 = 0.0;
    double pitchZero = 0.0;
    bool named88 = false;
    bool namedZero = false;
    project(0x88, &pitch88, &named88);
    project(0x00, &pitchZero, &namedZero);
    const double expected88 = 60.0 + 12.0 * std::log2(136.0 / 128.0);
    if (!named88 || !namedZero || std::abs(pitch88 - expected88) > 1e-6 ||
        std::abs(pitchZero - 72.0) > 1e-6) {
      std::fprintf(stderr,
                   "FAIL: the $F6 detune fold is wrong (0x88 -> %.6f semitones, want %.6f; 0x00 -> %.6f, want 12; "
                   "named=%d/%d)\n",
                   pitch88, expected88, pitchZero - 60.0, named88 ? 1 : 0, namedZero ? 1 : 0);
      return 1;
    }
    std::printf("PASS: $F6 detune folded (0x88 -> %.3f semitones, 0x00 -> +12, report names it)\n",
                pitch88 - 60.0);
  }

  // ---- THE TIE / KOFF STATE MACHINE (2026-11-15, the "notes play multiple times" round) ------------------
  //
  // The driver decides a tie from the PREVIOUS segment: L1 $1958-$1966 compares the last long note's `dur`
  // with its `gate` (BCS re-KON) and only ticks the pitch when the gate was still unexpired; L2 $3704-$370E
  // tests the previous note's gate countdown ($2D) and then the pitch. docs/203 folded with the NEXT
  // segment's `gate > dur`, which re-attacks a held chain the moment one segment is staccato - 154 spurious
  // attacks on L1 35 Journey's End. These two cases are the law's two directions:
  //   (a) a held segment (gate > dur) followed by a staccato one at the same pitch is ONE note;
  //   (b) a staccato segment (gate <= dur) followed by any segment is TWO notes.
  // Before the fix (a) produced two notes, so (a) fails on the unfixed build.
  {
    using akseq::codec::akao::Category;
    using akseq::codec::akao::Event;
    using akseq::codec::akao::Sequence;
    using akseq::codec::akao::SourceDriver;
    using akseq::codec::akao::Track;
    const auto projectTwo = [](std::int32_t firstGate, std::int32_t secondGate, std::size_t* noteCount,
                               std::int32_t* span) {
      Sequence sequence;
      sequence.driver = SourceDriver::LufiaSnes;
      sequence.ppqn = 48;
      Track track;
      const auto addNote = [&track](std::int32_t tick, std::int32_t dur, std::int32_t gate) {
        Event note;
        note.category = Category::Note;
        note.mnemonic = "note";
        note.opcode = 60;
        note.key = 60;
        note.duration = dur;
        note.tick = tick;
        note.raw = {static_cast<std::uint8_t>(dur), static_cast<std::uint8_t>(gate), 0x7F};
        track.events.push_back(std::move(note));
      };
      addNote(0, 10, firstGate);
      addNote(10, 10, secondGate);
      track.endTick = 20;
      sequence.tracks.push_back(track);
      akseq::hub::LufiaProjectionOptions options;
      options.driverId = "lufia1";
      const akseq::hub::LufiaProjectionResult result =
          akseq::hub::projectLufiaSequence(sequence, nullptr, options);
      *noteCount = result.score.tracks.empty() ? 0 : result.score.tracks[0].notes.size();
      *span = result.score.tracks.empty() || result.score.tracks[0].notes.empty()
                  ? 0
                  : result.score.tracks[0].notes[0].durationTicks;
    };
    std::size_t heldNotes = 0;
    std::size_t staccatoNotes = 0;
    std::int32_t heldSpan = 0;
    std::int32_t staccatoSpan = 0;
    projectTwo(/*firstGate=*/20, /*secondGate=*/10, &heldNotes, &heldSpan);
    projectTwo(/*firstGate=*/10, /*secondGate=*/20, &staccatoNotes, &staccatoSpan);
    if (heldNotes != 1 || heldSpan != 20 || staccatoNotes != 2) {
      std::fprintf(stderr,
                   "FAIL: the driver's tie law is not the projection's (held chain -> %zu note(s) spanning %d "
                   "tick(s), want 1 x 20; staccato chain -> %zu notes spanning %d, want 2)\n",
                   heldNotes, static_cast<int>(heldSpan), staccatoNotes,
                   static_cast<int>(staccatoSpan));
      return 1;
    }
    std::printf("PASS: tie law is the driver's own segment (held chain = 1 note of %d ticks, staccato = 2)\n",
                static_cast<int>(heldSpan));
  }

  // ---- A RETUNE THAT LANDS MID-NOTE IS A BEND (2026-11-15, "pitch bends are missing") --------------------
  //
  // MEASURED on the spcplay oracle with a probe built from L1 01 Departure (scratch/lufia/research/
  // probe_detune_midnote.spc): a tied C4 with `$F6 90` at tick 24 steps 252 -> 287 Hz (+204 cents =
  // 12*log2(0x90/0x80)) and back when `$F6 80` returns - the driver rewrites a sounding voice's PITCH. The
  // projection used to fold the offset into later notes only, so no slide was ever emitted (`bent=0` in the
  // shipped report); this case pins the slide and its target.
  {
    using akseq::codec::akao::Category;
    using akseq::codec::akao::Event;
    using akseq::codec::akao::Sequence;
    using akseq::codec::akao::SourceDriver;
    using akseq::codec::akao::Track;
    Sequence sequence;
    sequence.driver = SourceDriver::LufiaSnes;
    sequence.ppqn = 48;
    Track track;
    Event detune;
    detune.category = Category::Control;
    detune.mnemonic = "detune";
    detune.opcode = 0xF6;
    detune.tick = 0;
    detune.raw = {0, 0x80, 0};
    track.events.push_back(detune);
    Event note;
    note.category = Category::Note;
    note.mnemonic = "note";
    note.opcode = 60;
    note.key = 60;
    note.duration = 24;
    note.tick = 0;
    note.raw = {24, 192, 0x7F};  // a 192-tick gate keeps the voice sounding past tick 24
    track.events.push_back(note);
    Event retune = detune;
    retune.tick = 24;
    retune.raw = {0, 0x90, 0};
    track.events.push_back(retune);
    track.endTick = 192;
    sequence.tracks.push_back(track);
    akseq::hub::LufiaProjectionOptions options;
    options.driverId = "lufia1";
    const akseq::hub::LufiaProjectionResult result =
        akseq::hub::projectLufiaSequence(sequence, nullptr, options);
    bool named = false;
    for (const std::string& line : result.report) {
      if (line.find("PITCH SLIDES") != std::string::npos) named = true;
    }
    const double expected = 60.0 + 12.0 * std::log2(144.0 / 128.0);
    const bool ok = !result.score.tracks.empty() &&
                    result.score.tracks[0].slides.size() == 1 &&
                    result.score.tracks[0].slides[0].tick == 24 &&
                    std::abs(result.score.tracks[0].slides[0].endPitch - expected) < 1e-6 && named;
    if (!ok) {
      std::fprintf(stderr,
                   "FAIL: a mid-note $F6 retune is not projected as a bend (slides=%zu tick=%d end=%.6f want "
                   "%.6f named=%d)\n",
                   result.score.tracks.empty() ? 0 : result.score.tracks[0].slides.size(),
                   result.score.tracks.empty() || result.score.tracks[0].slides.empty()
                       ? -1
                       : static_cast<int>(result.score.tracks[0].slides[0].tick),
                   result.score.tracks.empty() || result.score.tracks[0].slides.empty()
                       ? 0.0
                       : result.score.tracks[0].slides[0].endPitch,
                   expected, named ? 1 : 0);
      return 1;
    }
    std::printf("PASS: a mid-note $F6 retune becomes a pitch slide (+%.1f cents at tick 24)\n",
                100.0 * (result.score.tracks[0].slides[0].endPitch - 60.0));
  }

  // ---- A MULTI-STEP $F6 SWEEP CLIMBS; IT DOES NOT DRIFT BACK (2026-11-17, "bends are not working well") -----
  //
  // MEASURED on the real fixture (Lufia 1 "12 Battle #1" track 0): the lead starts a note at tick 192 with
  // `$F6 0x71` (-2.005 semitones) and then walks the detune up in 9 steps to `0x7D` (-0.411) by tick 233 - a
  // ~160-cent scoop. The projection's slide target used to be `openNote.pitch - detuneSemitones + newDetune`,
  // i.e. it subtracted the CURRENT detune even though the open note's pitch had been folded with the detune at
  // note-on. Each step therefore re-added only the LAST step's delta and the sweep collapsed: the plan asked for
  // 62.995, 62.991, 62.989, 62.988 ... (the leaf pitch, ~63.0) instead of 62.995, 63.296, ... 64.589, and the
  // native engine held ~623 Hz while spcplay's solo render swept 631 -> 678 Hz (measured 2026-11-17; after the
  // fix the engine follows the oracle within a few cents and the post-sweep plateau is within 0.5 cent).
  //
  // The single-step case above cannot see this: with one retune from a 0x80 baseline the old formula is right
  // by accident. This pin is the sweep.
  {
    using akseq::codec::akao::Category;
    using akseq::codec::akao::Event;
    using akseq::codec::akao::Sequence;
    using akseq::codec::akao::SourceDriver;
    using akseq::codec::akao::Track;
    Sequence sequence;
    sequence.driver = SourceDriver::LufiaSnes;
    sequence.ppqn = 48;
    Track track;
    const auto detuneEvent = [](std::int32_t tick, std::uint8_t value) {
      Event detune;
      detune.category = Category::Control;
      detune.mnemonic = "detune";
      detune.opcode = 0xF6;
      detune.tick = tick;
      detune.raw = {0, value, 0};
      return detune;
    };
    // The stream order of the real song: the detune is read BEFORE the note on the same tick.
    track.events.push_back(detuneEvent(0, 0x71));
    Event note;
    note.category = Category::Note;
    note.mnemonic = "note";
    note.opcode = 60;
    note.key = 60;
    note.duration = 24;
    note.tick = 0;
    note.raw = {24, 192, 0x7F};  // a 192-tick gate keeps the voice sounding across the whole sweep
    track.events.push_back(note);
    const std::uint8_t kSteps[] = {0x72, 0x74, 0x7A, 0x7D};
    for (std::size_t i = 0; i < std::size(kSteps); ++i) {
      track.events.push_back(detuneEvent(24 * static_cast<std::int32_t>(i + 1), kSteps[i]));
    }
    track.endTick = 192;
    sequence.tracks.push_back(track);
    akseq::hub::LufiaProjectionOptions options;
    options.driverId = "lufia1";
    const akseq::hub::LufiaProjectionResult result =
        akseq::hub::projectLufiaSequence(sequence, nullptr, options);
    constexpr std::size_t kStepCount = sizeof(kSteps) / sizeof(kSteps[0]);
    const std::size_t slideCount = result.score.tracks.empty() ? 0 : result.score.tracks[0].slides.size();
    double worstError = 0.0;
    bool ok = !result.score.tracks.empty() && slideCount == kStepCount;
    if (ok) {
      const auto& slides = result.score.tracks[0].slides;
      for (std::size_t i = 0; i < slides.size(); ++i) {
        const double expected = 60.0 + 12.0 * std::log2(static_cast<double>(kSteps[i]) / 128.0);
        const double error = std::abs(slides[i].endPitch - expected);
        worstError = std::max(worstError, error);
        if (error > 1e-9 || slides[i].tick != 24 * static_cast<std::int32_t>(i + 1)) ok = false;
      }
    }
    if (!ok) {
      std::fprintf(stderr,
                   "FAIL: a multi-step $F6 sweep does not climb to the driver's pitches (slides=%zu worst "
                   "error=%.6f semitone(s); the plan must follow detune/0x80 at EVERY step, not only the first)\n",
                   slideCount, worstError);
      return 1;
    }
    std::printf(
        "PASS: a multi-step $F6 sweep climbs with the detune (0x71 -> 0x7D over 4 steps, worst error %.2e "
        "semitone)\n",
        worstError);
  }

  // ---- A $F6 THAT SHARES ITS TICK WITH THE NEXT NOTE IS NOT A BEND OF THE NEW NOTE ------------------------
  //
  // `$F6` is read before the note in the stream, so when both land on one tick the command rewrites the
  // PITCH of the voice the note-on immediately replaces. The slide it used to leave behind then outlived the
  // KON and detuned the NEW note (the engine resets its delta at every note-on, but the stale slide sorted
  // after the reset at the same frame). Six such pairs exist in the Lufia corpus (L2 "32 Battle #3" track 1/5,
  // "113 Battle #2" tracks 1/3/4/5); the projection now drops them.
  {
    using akseq::codec::akao::Category;
    using akseq::codec::akao::Event;
    using akseq::codec::akao::Sequence;
    using akseq::codec::akao::SourceDriver;
    using akseq::codec::akao::Track;
    Sequence sequence;
    sequence.driver = SourceDriver::LufiaSnes;
    sequence.ppqn = 48;
    Track track;
    Event detune;
    detune.category = Category::Control;
    detune.mnemonic = "detune";
    detune.opcode = 0xF6;
    detune.tick = 0;
    detune.raw = {0, 0x80, 0};
    track.events.push_back(detune);
    Event first;
    first.category = Category::Note;
    first.mnemonic = "note";
    first.opcode = 60;
    first.key = 60;
    first.duration = 24;
    first.tick = 0;
    first.raw = {24, 192, 0x7F};
    track.events.push_back(first);
    Event boundary = detune;
    boundary.tick = 24;
    boundary.raw = {0, 0x90, 0};
    track.events.push_back(boundary);
    Event second = first;
    second.opcode = 62;
    second.key = 62;
    second.tick = 24;
    track.events.push_back(second);
    track.endTick = 192;
    sequence.tracks.push_back(track);
    akseq::hub::LufiaProjectionOptions options;
    options.driverId = "lufia1";
    const akseq::hub::LufiaProjectionResult result =
        akseq::hub::projectLufiaSequence(sequence, nullptr, options);
    const std::size_t slides = result.score.tracks.empty() ? 0 : result.score.tracks[0].slides.size();
    const double secondPitch = result.score.tracks.empty() || result.score.tracks[0].notes.size() < 2
                                   ? 0.0
                                   : result.score.tracks[0].notes[1].pitch;
    const double expected = 62.0 + 12.0 * std::log2(144.0 / 128.0);
    if (slides != 0 || std::abs(secondPitch - expected) > 1e-9) {
      std::fprintf(stderr,
                   "FAIL: a $F6 sharing its tick with the next note left a stale bend (slides=%zu, new note "
                   "pitch=%.6f want %.6f)\n",
                   slides, secondPitch, expected);
      return 1;
    }
    std::printf("PASS: a $F6 shared with the next note's tick does not bend the new note\n");
  }

  // ---- EACH DRUM SOUNDS WITH ITS OWN KIT ENVELOPE (2026-11-15, the drums round) ---------------------------
  //
  // The driver's percussion path loads the kit entry's instrument (L1 `CALL $1EC9`, L2 `CALL $420F`) on every
  // hit, so a kit piece uses ITS row's ADSR1/ADSR2, not the track's `$FF adsr_*` state. The projection used to
  // leave a percussion track with only the program-0 melodic lane, so every drum decayed with the wrong
  // instrument. Journey's End's kit has 11 rows with distinct ADSR2 bytes, so its percussion tracks must now
  // carry envelope lane points AFTER tick 0 and the report must name them.
  {
    const fs::path je = l1Dir / "35 Journey's End.spc";
    if (fs::exists(je)) {
      const auto bytes = readFileBytes(je);
      auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
      if (!dec.ok()) {
        std::fprintf(stderr, "FAIL: decodeLufiaSpc failed for the kit-envelope check\n");
        return 1;
      }
      akseq::play::LufiaBankMaps maps;
      auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps);
      akseq::codec::akao::Sequence model = dec.value.sequence;
      model.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
      for (std::size_t k = 0; k < dec.value.percussion.size(); ++k) {
        const std::int16_t row =
            k < maps.percRow.size() ? static_cast<std::int16_t>(maps.percRow[k]) : std::int16_t{-1};
        model.percussionMapping.push_back({dec.value.percussion[k].note, row, dec.value.percussion[k].pan});
      }
      akseq::hub::LufiaProjectionOptions options;
      options.driverId = "lufia1";
      const akseq::hub::LufiaProjectionResult result =
          akseq::hub::projectLufiaSequence(model, bank.get(), options);
      bool named = false;
      for (const std::string& line : result.report) {
        if (line.find("kit envelope lane point(s)") != std::string::npos) named = true;
      }
      std::size_t percussionTracks = 0;
      std::size_t kitLanes = 0;
      for (const auto& track : result.score.tracks) {
        if (track.voiceKind != "percussion") continue;
        ++percussionTracks;
        for (const auto& lane : track.envelopes) {
          if (lane.tick > 0) ++kitLanes;
        }
      }
      if (!named || percussionTracks == 0 || kitLanes == 0) {
        std::fprintf(stderr,
                     "FAIL: the kit rows' ADSR never reaches the percussion tracks (percussion tracks=%zu, "
                     "kit lane points=%zu, report named=%d)\n",
                     percussionTracks, kitLanes, named ? 1 : 0);
        return 1;
      }
      // The kit row's own trigger key must ride the bank row (the hub drum record's key).
      bool sawKitKey = false;
      for (std::size_t r = 0; r < bank->articulations.size(); ++r) {
        const auto& art = bank->articulations[r];
        if (art.percussionIndex < 0) continue;
        if (art.drumUnityKey >= 0) sawKitKey = true;
      }
      if (!sawKitKey) {
        std::fprintf(stderr, "FAIL: kit rows carry no drumUnityKey (the hub drum records fall back to key 60)\n");
        return 1;
      }
      std::printf("PASS: kit envelopes projected (%zu percussion track(s), %zu kit lane point(s), keys named)\n",
                  percussionTracks, kitLanes);
    }
  }

  std::printf("PASS: lufia_spc (synthetic + %d L1 + %d L2 SPCs + %d ROMs + bank + bridge + audio)\n",
              l1Count, l2Count, romsChecked);
  return 0;
}
