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
  // THE DRIVER IMAGE IS THE IDENTITY, NOT THE CARTRIDGE'S NAME.
  //
  // WHAT WAS HERE, AND WHY IT IS GONE. This probe required the internal title at file 0xFFC0 to read
  // `FINAL FANTASY 5`. That is a GAME NAME rather than a fact about the music system: it refused a
  // translated, renamed or differently-dumped image of the same game, and it refused any other cartridge
  // that carries the same AKAO SNES V3 driver in the same place -- a music system this build can already
  // read. The identity a driver probe should test is the DRIVER.
  //
  // WHAT REPLACES IT. The driver's own bytes, compared against the image this tree's generated table was
  // built from. `tools/ff5/driver/ff5_driver_reference.md:26` gives the mapping -- file offset =
  // 0x4044F + ARAM address, valid for ARAM $0000-$18FF -- and MEASURED against the tree's own ROM copy,
  // ARAM $0200-$18FF is byte-identical: 0 of 5888 bytes differ. The low 512 bytes are the driver's
  // RUNTIME STATE and are deliberately outside the comparison, exactly because a snapshot's copy of them
  // differs per song (measured: 505 of 512 differ).
  //
  // THE SECOND FACT THE TITLE NEVER COULD PROVE: the driver must be where the generated per-song table's
  // ARAM addresses assume. These bytes say that directly.
  const std::uint32_t base = kFf5RomDriverBase;
  constexpr std::size_t kFingerprintFirst = 0x0200;
  constexpr std::size_t kFingerprintLast = 0x1900;  // the documented valid window ends at ARAM $18FF
  if (base + kFingerprintLast > rom.size()) {
    p.reason = "the image is too small to hold the driver image at 0x4044F";
    return p;
  }
  std::size_t differing = 0;
  for (std::size_t i = kFingerprintFirst; i < kFingerprintLast; ++i) {
    if (rom[base + i] != kFf5DriverImage[i]) ++differing;
  }
  if (differing != 0) {
    p.reason = "the driver image at 0x4044F is not the AKAO SNES V3 image this song table was built "
               "against (" + std::to_string(differing) + " of " +
               std::to_string(kFingerprintLast - kFingerprintFirst) + " bytes differ)";
    return p;
  }
  p.isFf5Rom = true;
  p.songCount = kFf5RomSongs.size();
  p.reason = "the AKAO SNES V3 driver image is present at 0x4044F, byte for byte";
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
  // ---- THE DSP BLOCK IS NOT OPTIONAL, AND LEAVING IT ZERO COST THE SAMPLE DIRECTORY ------------------
  //
  // This used to be left entirely zeroed, on the reasoning that the DSP registers are runtime state rather
  // than song data. THAT REASONING WAS WRONG FOR ONE REGISTER, and it is the register that decides which
  // sample every note plays: `readFf5SampleDirectory` takes the directory's PAGE from DSP `$5D` (DIR), so a
  // zero DSP block points the directory at ARAM `$0000` instead of `$1B00`.
  //
  // MEASURED on "The Battle" (`scratch/ff5/tempo/probe_directory.cpp`): the raw directory bytes at `$1B00`
  // are IDENTICAL between the synthesised image and the snapshot -- the DATA was always right -- but the
  // synthesised one reported 3 present song slots against the snapshot's 10, because it was reading
  // zero-page state and driver code as if they were directory entries. That truncated `songSampleIds` to 3,
  // which is what the FF5 export reported as "the song's own sample block is expected to hold 10 entries in
  // slots 32-41; found 3", and a truncated directory is a wrong-sample defect of exactly the kind this round
  // is chasing.
  //
  // THE VALUES ARE MEASURED CONSTANTS, NOT COPIED RUNTIME STATE. Three registers are IDENTICAL in all 68
  // snapshots, which is what the driver writing them at boot looks like -- verified register by register
  // (`scratch/ff5/tempo/probe_dsp_boot.py`):
  //
  //     $5D DIR   = 0x1B   the sample directory page: ARAM $1B00, the address the driver uses
  //     $6D ESA   = 0xD2   the echo ring's start page
  //     $7D EDL   = 0x05   its length
  //     $0C/$1C MVOL = 0x7F  master volume, full (the driver's own `MOV $0C,#$7F` at $0272)
  //
  // Everything ELSE in the block is genuinely per-song runtime state and is deliberately left zero --
  // measured as varying across the corpus: EFB/EVOL (the echo a song chose), EON/PMON/NON (per-voice
  // routing), KON/KOFF/ENDX (playback strobes), FLG (echo-enable plus the mute bit), and every per-voice
  // register. Copying one snapshot's values would be claiming another song's echo settings as this one's,
  // which is the mistake docs/31 records in the opposite direction. In particular FLG stays 0: this project
  // has no established FF5 echo preset from these registers, and 0 means "echo disabled", which is the
  // honest default for an image that is not asserting one.
  {
    constexpr std::size_t kDsp = kSpcHeaderBytes + kAramBytes;
    static_assert(kSpcHeaderBytes + kAramBytes + kDspBytes == kSpcTotal,
                  "a .spc is the header, then ARAM, then the DSP register file");
    spc[kDsp + 0x5D] = 0x1B;  // DIR  -> ARAM $1B00, where the sample directory was copied above
    spc[kDsp + 0x6D] = 0xD2;  // ESA  -> the echo ring's start page
    spc[kDsp + 0x0C] = 0x7F;  // MVOL_L, the driver's own full-scale master volume
    spc[kDsp + 0x1C] = 0x7F;  // MVOL_R
    // ---- THE SONG'S OWN ECHO, FROM ITS SNAPSHOT, NOT A CORPUS DEFAULT ------------------------------
    //
    // THIS BLOCK USED TO WRITE ONE DEFAULT FOR EVERY SONG -- EDL 5, EVOL 0x20, EON 0xFF, EFB 100 -- and
    // the consequence was measurable: every ROM-imported FF5 song came out at depth 2580 of 10240, 25.2 %
    // wet, whatever the cartridge did. The user's "The Battle" is EVOL 25 (depth 2015) and "Fate in Haze"
    // is EVOL 60 (depth 4837), so the default was wrong for both, in opposite directions. The comment
    // above used to justify the zeros by saying the echo registers are runtime state that cannot be
    // copied from another song -- which is true, and was the reason to CAPTURE them per song rather than
    // to ship a constant. `tools/make_ff5_table.py` now reads EON ($4D), EVOL ($2C/$3C) and EDL ($7D) out
    // of each snapshot's DSP file and the table carries them (Ff5RomSong::echoOn/echoVolume/echoDelay).
    //
    // VERIFIED on the live cartridge: "The Battle" measures EON 0x43, EVOL 25, EDL 5, and the table row
    // for song 107 reads 67, 25, 5 -- the capture and the generator agree.
    spc[kDsp + 0x7D] = static_cast<std::uint8_t>(song.echoDelay & 0x0F);   // EDL, 16 ms units
    spc[kDsp + 0x2C] = song.echoVolume;                                     // EVOL_L
    spc[kDsp + 0x3C] = song.echoVolume;                                     // EVOL_R
    spc[kDsp + 0x4D] = song.echoOn;                                         // EON, the routing mask
    spc[kDsp + 0x0D] = 100;                                                 // EFB, 100/127 in all 68
    // ---- THE FIR TAPS, WHICH THIS BLOCK USED TO LEAVE AT ZERO AND THEREBY SILENCE THE ECHO ----------
    //
    // MEASURED 2026-10-18, from the user's own report ("the preview sandbox for the song info is not
    // playing the echo"): an FF5 ROM song's preview ran the S-DSP echo unit for 63,999 steps with the state
    // present and enabled, and produced **audible=0** wet samples. The reason is here: the synthesised
    // snapshot wrote EDL/EVOL/EON/EFB and left the eight FIR registers zeroed, and an all-zero FIR filter
    // multiplies the echo buffer by zero — a wired, enabled, completely silent echo.
    //
    // FIR SET 0 (the identity set, `7F 00 00 00 00 00 00 00`) is the right fill: docs/44 §5.2.1 records it
    // as the selection in 56 of 56 songs, and `convertFf5SongToFf7` already carries the same identity
    // fallback for the converted path. The per-song table does not carry a FIR column, so a song whose
    // snapshot selected another set is a known limit of the ROM route (its own `.spc` carries the exact
    // filter, and that route reads it). A zeroed filter was never a defensible default.
    spc[kDsp + 0x0F] = 0x7F;  // FIR0 = identity tap
    for (std::size_t tap = 1; tap < 8; ++tap) {
      spc[kDsp + 0x0F + tap * 0x10] = 0x00;  // FIR1..FIR7 = 0
    }
  }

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
  auto converted = decodeFf5SpcToFf7(*spc, options);
  if (!converted.ok()) return converted;
  // THE PROVENANCE OF THIS ECHO STATE IS NOT A CAPTURE, and the export path depends on saying so.
  // `decodeFf5SpcToFf7` reads a snapshot's DSP block and tags the state "FF5 snapshot DSP registers", which
  // is true for a real `.spc` — but THIS image was synthesised from the per-song table, so its FIR is the
  // identity fallback rather than this song's filter. The output encoders TRUST a snapshot-derived source
  // and write it into the exported file; for a ROM import that would replace the user's own snapshot's
  // measured echo with a default. The retag makes the writer keep the base DSP block instead (docs/87 §6,
  // the echo trust rule). Playback still uses the values below — they are the measured per-song echo.
  converted.value.snesEcho.source =
      "FF5 ROM-import echo state from the per-song cartridge table (synthesised snapshot, identity FIR; "
      "docs/44 5.2.1)";
  return converted;
}

}  // namespace akseq::codec::snes
