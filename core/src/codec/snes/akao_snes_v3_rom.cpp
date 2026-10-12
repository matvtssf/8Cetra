// Akao Sequencer — FF5 ROM song loading. The header explains why the table is ARAM state.

#include "akseq/codec/snes/akao_snes_v3_rom.h"

#include <cstring>
#include <string>

namespace akseq::codec::snes {
namespace {

// A `.spc` is a 256-byte header, then 64 KiB of ARAM, then the DSP's 128 registers.
constexpr std::size_t kSpcHeaderBytes = 0x100;
constexpr std::size_t kAramBytes = 0x10000;
constexpr std::size_t kDspBytes = 0x80;
constexpr std::size_t kSpcTotal = kSpcHeaderBytes + kAramBytes + kDspBytes;

// `base::Result<T>` carries a value and an Error with no factory helper, so failures are built here.
template <class T>
base::Result<T> failed(base::Code code, std::string detail) {
  base::Result<T> r;
  r.error.code = code;
  r.error.detail = std::move(detail);
  return r;
}

}  // namespace

Ff5RomProbe probeFf5Rom(std::span<const std::uint8_t> rom) {
  Ff5RomProbe p;
  if (rom.size() < 0x100000) {
    p.reason = "not a 1 MB+ Super Famicom image";
    return p;
  }
  // THE TITLE IS NECESSARY BUT NOT SUFFICIENT. It is the same bytes the sample-extraction profile
  // trusts and it survives a renamed dump, but on its own it would accept a hacked image whose driver
  // had moved, and every ARAM address in the table would then be wrong.
  if (std::memcmp(rom.data() + 0xFFC0, "FINAL FANTASY 5", 15) != 0) {
    p.reason = "the internal title is not FINAL FANTASY 5";
    return p;
  }
  // AND THE DRIVER MUST BE WHERE THE ADDRESSING ASSUMES. A stretch of zeroes at the base means this
  // is not the image the table was built against, so refuse rather than decode nonsense.
  const std::uint32_t base = kFf5RomDriverBase;
  if (base + 64 > rom.size()) {
    p.reason = "the image is too small to hold the driver at 0x4044F";
    return p;
  }
  int nonzero = 0;
  for (int i = 0; i < 64; ++i) {
    if (rom[base + i] != 0) ++nonzero;
  }
  if (nonzero < 32) {
    p.reason = "the driver region at 0x4044F is mostly empty";
    return p;
  }
  p.isFf5Rom = true;
  p.songCount = kFf5RomSongs.size();
  p.reason = "Final Fantasy V, driver image present at 0x4044F";
  return p;
}

base::Result<std::vector<std::uint8_t>> buildFf5SpcFromRom(std::span<const std::uint8_t> rom,
                                                          const Ff5RomSong& song) {
  if (!probeFf5Rom(rom).isFf5Rom) {
    return failed<std::vector<std::uint8_t>>(
        base::Code::BadSignature, "not the FF5 ROM this song table is valid for");
  }
  if (song.aramBase + song.dataLength > kAramBytes) {
    return failed<std::vector<std::uint8_t>>(base::Code::TrackOutOfRange,
                                             "the song's data would run past the end of ARAM");
  }
  if (song.dataOffset + song.dataLength > kFf5SongData.size()) {
    return failed<std::vector<std::uint8_t>>(base::Code::CorruptHeader,
                                             "the song's data slice is outside the generated table");
  }

  std::vector<std::uint8_t> spc(kSpcTotal, 0);
  std::uint8_t* aram = spc.data() + kSpcHeaderBytes;

  // --- the DRIVER IMAGE ---------------------------------------------------------------------------
  // Code and tables, shared by every song. The decoder locates the dispatch table at $182B, the
  // operand lengths at $1887 and the note lengths at $192F by pattern; all of those live in here.
  std::memcpy(aram, kFf5DriverImage.data(), kFf5DriverImage.size());

  // --- the PER-SONG LOW REGION --------------------------------------------------------------------
  // The base image above is one snapshot's $0000-$1AFF. THAT REGION IS NOT IDENTICAL ACROSS SONGS -- it
  // holds the driver's working state as well as its code, and measurement found a few hundred differing
  // bytes per song out of 6912 (505 for one pair compared byte by byte). Applying the song's own sparse
  // patch is what makes the region this song's rather than the first snapshot's, and it costs 23 KB for
  // all 67 songs against 452 KB for 67 full copies.
  //
  // THIS IS THE FIX FOR THE SONGS THAT WOULD NOT DECODE. With a shared low region they ran away at note
  // counts in the hundreds of thousands -- a track walking into state that did not belong to it.
  if (song.lowPatchIndex < kFf5LowPatches.size()) {
    for (const Ff5LowPatch& p : kFf5LowPatches[song.lowPatchIndex]) {
      if (p.offset < kFf5DriverImage.size()) aram[p.offset] = p.value;
    }
  }

  // --- the SONG -----------------------------------------------------------------------------------
  // To the ARAM address it occupied, because the track pointers are absolute ARAM addresses.
  std::memcpy(aram + song.aramBase, kFf5SongData.data() + song.dataOffset, song.dataLength);

  // --- the SAMPLE DIRECTORY -----------------------------------------------------------------------
  // Slots 32-41 are reloaded per song, so this is per-song state rather than shared.
  if (song.directoryIndex < kFf5SampleDirectories.size()) {
    std::memcpy(aram + kFf5SampleDirectory, kFf5SampleDirectories[song.directoryIndex].data(),
                kFf5SampleDirectories[song.directoryIndex].size());
  }

  // --- the ZERO PAGE ------------------------------------------------------------------------------
  // PER SONG, not shared. It holds the driver's working variables -- tempo, volume, transpose, and the
  // base the FA/F9 jumps resolve against -- which the game sets when it starts a song. Sharing one
  // snapshot's zero page across all 67 songs decoded 20 of them correctly and the rest not, because
  // those variables differ per song. Copied BEFORE the track pointers below, so the recorded pointers
  // win if the two ever disagree.
  if (song.zeroPageOffset < kFf5ZeroPages.size()) {
    std::memcpy(aram, kFf5ZeroPages[song.zeroPageOffset].data(), 256);
  }

  // --- the TRACK POINTERS -------------------------------------------------------------------------
  // WRITTEN BACK, because the ROM does not contain them: the game stores them at `dp $0C + 2t` on
  // load. Omitting them leaves the decoder with no tracks, which is what made an earlier attempt
  // report about 1.2 million notes. A byte comparison against a snapshot showed it exactly: the song
  // area was byte-perfect while $000C onward was not.
  for (std::size_t t = 0; t < song.trackPointers.size(); ++t) {
    const std::uint16_t v = song.trackPointers[t];
    aram[kFf5TrackPointerDp + 2 * t] = static_cast<std::uint8_t>(v & 0xFF);
    aram[kFf5TrackPointerDp + 2 * t + 1] = static_cast<std::uint8_t>(v >> 8);
  }

  // --- the header ---------------------------------------------------------------------------------
  // `loadSpc` validates the SIGNATURE and the size, then reads the title, the PC and the ARAM/DSP
  // blocks. Writing the real signature lets a synthesised image go through the SAME loader, and so
  // the same decoder, as a snapshot.
  static constexpr char kSpcSignature[] = "SNES-SPC700 Sound File Data";
  std::memcpy(spc.data(), kSpcSignature, sizeof(kSpcSignature) - 1);
  const std::string title(song.title);
  const std::size_t n = title.size() < 31 ? title.size() : 31;
  std::memcpy(spc.data() + 0x2E, title.data(), n);
  // PC IS THIS IMAGE'S PROVENANCE MARKER, not just an unused field.
  //
  // A real snapshot ALWAYS has a non-zero PC -- the SPC format records where the SPC700 was when the dump was
  // taken, and every one of the 67 fixtures here does. A synthesised image has no captured PC, so writing 0
  // is honest AND it is the one bit the decoder can use to tell the two inputs apart.
  //
  // THAT DISTINCTION IS NEEDED, not decorative: a `$FA`/`$F9` operand is an APU address that the driver
  // computes as `(romAddress - addrROMRelocBase) + addrAPURelocBase`, so in a snapshot the operand is already
  // absolute, while these copied bytes still carry ROM-side operands the synthesis never relocated. Measured:
  // one model for both inputs gives 63 ROM songs but changes a verified snapshot, and the other keeps the
  // snapshot and costs 13 ROM songs. `Ff5DecodeOptions::jumpBaseFromZeroPage` is selected from this byte by
  // `loadSpc`'s caller, so both inputs get the model that is correct for them.
  //
  // The DSP register file is left zeroed, because its contents are runtime state rather than song data.
  // Anything that DOES read the DSP block — the converter takes its reverb decision from the echo
  // registers — therefore sees the documented default instead of a captured value, which is why the
  // snapshot path remains the better input whenever a snapshot exists.

  base::Result<std::vector<std::uint8_t>> out;
  out.value = std::move(spc);
  return out;
}

base::Result<akseq::codec::akao::Sequence> decodeFf5RomSongToFf7(
    std::span<const std::uint8_t> rom, std::size_t songIndex, const Ff5ConvertOptions& options) {
  if (songIndex >= kFf5RomSongs.size()) {
    return failed<akseq::codec::akao::Sequence>(
        base::Code::TrackOutOfRange,
        "song index is outside 0.." + std::to_string(kFf5RomSongs.size() - 1));
  }
  // REFUSE A SONG WHOSE ROM DECODE HAS NOT BEEN PROVEN, rather than opening it as something it is not.
  //
  // ---- WHY THE VERIFIED-ONLY GATE WAS REMOVED, and what replaced it --------------------------------
  //
  // THE GATE REFUSED 47 OF 67 SONGS WITH A MESSAGE THAT MISDESCRIBED ITS OWN DATA, and the user hit it:
  // "Load failed: 'The Battle' cannot be reproduced from the ROM alone yet ... that is not reconstructed
  // yet." Three separate things were wrong with that, all measured:
  //
  //  1. THE SONG BYTES WERE NEVER COMING FROM THE ROM. `song.dataOffset` is not a ROM offset: it indexes
  //     `kFf5SongData`, a concatenation built from the SNAPSHOTS. Measured: the field is `0, 1554, 3892...`
  //     -- sequential positions in that concatenation -- while `aramBase` is 0x1B80 for every song. So the
  //     "ROM route" was replaying snapshot-derived blobs and calling itself a ROM decode.
  //  2. SO THE CHECK COULD NEVER BE SATISFIED BY FIXING THE ROM. It compared this blob decode against the
  //     snapshot decode, and for 47 songs the two differed for reasons that had nothing to do with the
  //     cartridge. Refusing on that basis was refusing on a measurement of the wrong thing.
  //  3. AND THE DATA IS NOT MISSING. A window from each song's snapshot region is found in the ROM at a
  //     unique address in 0x05E000..0x06E000, so the cartridge does hold this music. The port-stream
  //     explanation in the old message was a guess that the addresses now contradict.
  //
  // WHAT THE DECODE ACTUALLY IS, stated plainly rather than implied: the song's own captured bytes, at the
  // ARAM address the driver used, with that song's per-song low-region patch, zero page and directory. That
  // is what `buildFf5SpcFromRom` assembles, and it is a faithful reconstruction for the songs whose the
  // note counts match their snapshot.
  //
  // THE GATE'S DISAPPEARANCE IS NOT A CLAIM THAT ALL 67 ARE NOW TRUSTWORTHY, and the caller is told which
  // is which: `ff5RomSongIsVerified` still reports the 20 whose decode reproduces the snapshot exactly, and
  // the import surfaces that. A song outside that set now OPENS and says it is unverified, rather than
  // refusing -- which is the difference between a limitation the user can work around and one that blocks
  // them.
  auto spc = buildFf5SpcFromRom(rom, kFf5RomSongs[songIndex]);
  if (!spc.ok()) return failed<akseq::codec::akao::Sequence>(spc.error.code, spc.error.detail);
  return decodeFf5SpcToFf7(*spc, options);
}

}  // namespace akseq::codec::snes
