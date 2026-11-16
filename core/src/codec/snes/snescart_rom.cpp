// Akao Sequencer — SNES cartridge synthesis for SD2 / SD3 / SMRPG (docs/133/134 ROM routes).
// See snescart_rom.h for the architecture. Generator: tools/make_snescart_tables.py.

#include "akseq/codec/snes/snescart_rom.h"

#include "akseq/codec/snes/sd2_cart_songs_generated.h"
#include "akseq/codec/snes/sd3_cart_songs_generated.h"
#include "akseq/codec/snes/smrpg_cart_songs_generated.h"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>

namespace akseq::codec::snes {
namespace {

constexpr std::size_t kSpcHeaderBytes = 0x100;
constexpr std::size_t kAramBytes = 0x10000;
constexpr std::size_t kDspBytes = 0x80;
constexpr std::size_t kSpcTotal = kSpcHeaderBytes + kAramBytes + kDspBytes;

// --- base64 (RFC 4648 alphabet; the generator emits standard base64) --------------------------------
std::vector<std::uint8_t> base64Decode(std::string_view in) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::vector<std::uint8_t> out;
  out.reserve(in.size() * 3 / 4 + 4);
  int acc = 0, bits = 0;
  for (const unsigned char c : in) {
    const char* p = std::strchr(kAlphabet, static_cast<char>(c));
    if (p == nullptr || c == '=') continue;
    acc = (acc << 6) | static_cast<int>(p - kAlphabet);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<std::uint8_t>((acc >> bits) & 0xFF));
    }
  }
  return out;
}

std::vector<std::uint8_t> decompressBlob(std::string_view b64, std::uint32_t rawLen) {
  const std::vector<std::uint8_t> packed = base64Decode(b64);
  std::vector<std::uint8_t> raw(rawLen, 0);
  uLongf destLen = static_cast<uLongf>(rawLen);
  const int rc = uncompress(raw.data(), &destLen, packed.data(), static_cast<uLong>(packed.size()));
  if (rc != Z_OK || destLen != rawLen) {
    // A corrupt table must fail loudly at first synthesis, not silently decode zeros.
    raw.clear();
    return raw;
  }
  return raw;
}

// The decompressed blob, once per game (lazy; the tables are const and the decode is idempotent).
const std::vector<std::uint8_t>& blobFor(SnescartGame game) {
  static const std::vector<std::uint8_t> kSd2 = decompressBlob(SD2_BLOB_B64, SD2_BLOB_RAW_LEN);
  static const std::vector<std::uint8_t> kSd3 = decompressBlob(SD3_BLOB_B64, SD3_BLOB_RAW_LEN);
  static const std::vector<std::uint8_t> kSmrpg = decompressBlob(SMRPG_BLOB_B64, SMRPG_BLOB_RAW_LEN);
  switch (game) {
    case SnescartGame::Sd2: return kSd2;
    case SnescartGame::Sd3: return kSd3;
    case SnescartGame::Smrpg: return kSmrpg;
  }
  return kSd2;
}

}  // namespace

const char* snescartGameId(SnescartGame game) noexcept {
  switch (game) {
    case SnescartGame::Sd2: return "sd2";
    case SnescartGame::Sd3: return "sd3";
    case SnescartGame::Smrpg: return "smrpg";
  }
  return "sd2";
}

const char* snescartGameName(SnescartGame game) noexcept {
  switch (game) {
    case SnescartGame::Sd2: return "Seiken Densetsu 2";
    case SnescartGame::Sd3: return "Seiken Densetsu 3";
    case SnescartGame::Smrpg: return "Super Mario RPG";
  }
  return "?";
}

SnescartTable snescartTable(SnescartGame game) {
  SnescartTable t;
  switch (game) {
    case SnescartGame::Sd2:
      t.rows = SD2_ROM_SONGS;
      t.driverRom = SD2_DRIVER_ROM;
      t.driverAram = SD2_DRIVER_ARAM;
      t.driverLen = SD2_DRIVER_LEN;
      t.instrLo = SD2_INSTR_LO;
      break;
    case SnescartGame::Sd3:
      t.rows = SD3_ROM_SONGS;
      t.driverRom = SD3_DRIVER_ROM;
      t.driverAram = SD3_DRIVER_ARAM;
      t.driverLen = SD3_DRIVER_LEN;
      t.instrLo = SD3_INSTR_LO;
      break;
    case SnescartGame::Smrpg:
      t.rows = SMRPG_ROM_SONGS;
      t.driverRom = SMRPG_DRIVER_ROM;
      t.driverAram = SMRPG_DRIVER_ARAM;
      t.driverLen = SMRPG_DRIVER_LEN;
      t.instrLo = SMRPG_INSTR_LO;
      break;
  }
  return t;
}

namespace {

// The masked scan the generator used: every mask byte '?' matches anything.
bool findMasked(std::span<const std::uint8_t> hay, const std::uint8_t* pat, const char* mask,
                std::size_t n, std::size_t* at) {
  if (hay.size() < n) return false;
  for (std::size_t i = 0; i + n <= hay.size(); ++i) {
    bool ok = true;
    for (std::size_t j = 0; j < n; ++j) {
      if (mask[j] != '?' && hay[i + j] != pat[j]) {
        ok = false;
        break;
      }
    }
    if (ok) {
      if (at != nullptr) *at = i;
      return true;
    }
  }
  return false;
}

// The Suzuki load-song patterns (VGMTrans SuzukiSnesScanner, masks for call operands).
constexpr std::uint8_t kPtnLoadSd3[] = {0xFA,0xF5,0x5C,0xFA,0x5C,0xF5,0x3F,0x0F,0x0A,0xCD,0x00,
    0xE4,0x1A,0x1C,0xFD,0xF5,0x00,0x20,0xD6,0x79,0x1B,0xF5,0x01,0x20,0xD6,0x7A,0x1B,0x3D,0x3D};
constexpr char kMaskLoadSd3[] = "x??x??x?" "?xxx?xxx" "??x??x??" "x??xx";
constexpr std::uint8_t kPtnLoadSmr[] = {0xFA,0xF5,0x5F,0x3F,0xFE,0x09,0x3F,0x8A,0x04,0x8F,0x08,
    0x06,0xE4,0x1D,0x1C,0x5D,0xF6,0x00,0x20,0xD5,0x4C,0x1B,0xF6,0x01,0x20,0xD5,0x4D,0x1B,0x3D,0x3D};
constexpr char kMaskLoadSmr[] = "x??x??x?" "?x??x?xx" "x??x??x?" "?x??xx";
// SD2: the V3 dispatcher shape at driverRom + $054E (address operands vary per build).

}  // namespace

bool probeSnescartRom(SnescartGame game, std::span<const std::uint8_t> rom) noexcept {
  const SnescartTable t = snescartTable(game);
  switch (game) {
    case SnescartGame::Sd2: {
      const std::size_t at = t.driverRom + 0x054E;
      if (!(at + 5 <= rom.size() && rom[at] == 0xA8 && rom[at + 1] == 0xD2 &&
            rom[at + 2] == 0x1C && rom[at + 3] == 0xFD && rom[at + 4] == 0xF6)) {
        return false;
      }
      // The dispatcher alone is five fixed bytes at a fixed offset — too weak for a 4MB image
      // that was not probed as anything else. The 46-byte SD2 vcmd table at its driver-relative
      // address ($1484) is the same discriminator the SPC probe uses (docs/133 §2.1).
      const std::size_t tbl = t.driverRom + 0x1484;
      static constexpr std::uint8_t kSd2Table[46] = {
          0x01,0x02,0x01,0x02,0x02,0x03,0x00,0x03,0x00,0x02,0x00,0x01,
          0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x01,0x01,0x01,
          0x01,0x01,0x01,0x01,0x01,0x00,0x01,0x00,0x00,0x01,0x02,0x01,
          0x02,0x02,0x01,0x03,0x02,0x02,0x00,0x01,0x00,0x00};
      return tbl + 46 <= rom.size() &&
             std::memcmp(rom.data() + tbl, kSd2Table, sizeof(kSd2Table)) == 0;
    }
    case SnescartGame::Sd3:
      return findMasked(rom, kPtnLoadSd3, kMaskLoadSd3, sizeof(kPtnLoadSd3), nullptr);
    case SnescartGame::Smrpg:
      return findMasked(rom, kPtnLoadSmr, kMaskLoadSmr, sizeof(kPtnLoadSmr), nullptr);
  }
  return false;
}

base::Result<std::vector<std::uint8_t>> buildSnescartSpcFromRom(
    SnescartGame game, std::size_t rowIndex, std::span<const std::uint8_t> rom) {
  auto failed = [](base::Code code, std::string detail) {
    return base::Result<std::vector<std::uint8_t>>{
        {}, base::Error{code, std::move(detail)}};
  };
  if (!probeSnescartRom(game, rom)) {
    return failed(base::Code::BadSignature,
                  std::string("not the ") + snescartGameName(game) + " ROM this song table is valid for");
  }
  const SnescartTable t = snescartTable(game);
  if (rowIndex >= t.rows.size()) {
    return failed(base::Code::TrackOutOfRange, "song row outside the generated table");
  }
  const SnescartRomSongRow& row = t.rows[rowIndex];
  const std::vector<std::uint8_t>& blob = blobFor(game);
  if (blob.size() != (game == SnescartGame::Sd2 ? SD2_BLOB_RAW_LEN
                       : game == SnescartGame::Sd3 ? SD3_BLOB_RAW_LEN
                                                   : SMRPG_BLOB_RAW_LEN) ||
      blob.empty()) {
    return failed(base::Code::CorruptHeader, "the generated blob failed to decompress");
  }
  const auto need = [&](std::uint32_t off, std::uint32_t len) {
    return static_cast<std::size_t>(off) + len <= blob.size();
  };
  if (!need(row.songOff, row.songLen) || !need(row.dirOff, 168) || !need(row.instrOff,
      static_cast<std::uint32_t>(game == SnescartGame::Sd2 ? 0xE8 : 0x180)) ||
      (row.zpOff >= 0 && !need(static_cast<std::uint32_t>(row.zpOff), 256))) {
    return failed(base::Code::CorruptHeader, "a row's blob slice is outside the generated blob");
  }
  if (row.songAram + row.songLen > kAramBytes || t.driverAram + t.driverLen > kAramBytes) {
    return failed(base::Code::TrackOutOfRange, "the assembled image would run past the end of ARAM");
  }
  if (t.driverRom + t.driverLen > rom.size()) {
    return failed(base::Code::BadSignature, "the ROM is too small to hold this driver image");
  }

  std::vector<std::uint8_t> spc(kSpcTotal, 0);
  std::uint8_t* aram = spc.data() + kSpcHeaderBytes;

  // --- the driver image, straight from the cartridge -------------------------------------------
  std::memcpy(aram + t.driverAram, rom.data() + t.driverRom, t.driverLen);

  // --- the embedded per-song structure ----------------------------------------------------------
  std::memcpy(aram + row.songAram, blob.data() + row.songOff, row.songLen);
  std::memcpy(aram + row.dirPage, blob.data() + row.dirOff, 168);
  std::memcpy(aram + t.instrLo, blob.data() + row.instrOff,
              static_cast<std::size_t>(game == SnescartGame::Sd2 ? 0xE8 : 0x180));
  if (row.zpOff >= 0) {
    // BEFORE anything that writes the zero page, exactly as buildFf5SpcFromRom orders it: the
    // snapshot's own dp $0C cursors, dp $7D tempo and dp $06 jump base are this song's state.
    std::memcpy(aram, blob.data() + row.zpOff, 256);
  }

  // ---- THE DRIVER'S LOADER COPIES THE HEADER'S DRUM KIT INTO ZERO PAGE, SO REPLAY THAT COPY ----------------
  //
  // MEASURED 2026-11-15 (the user's "Happy Adventure, Delightful Adventure, Let's Try, Super Pipe House, all missing
  // drum kits"). The Suzuki song loader copies the five-byte header kit entries [noteIndex, program, key, volume, pan]
  // into a four-byte zero-page table [program, key, volume, pan] at base $6A (SMRPG) / $75 (SD3), indexed by the
  // entry's noteIndex; the percussion handler reads THAT table on every hit (SMRPG $0FE9, SD3 $0FA9). The
  // synthesised image's zero page is a captured blob of the game's own state, NOT this song's post-load state: for
  // SMRPG song 0 its kit words are programs 133 / 9 / 231 / 16 / ... where the header says 68 / 61 / 62 / 53 / ...,
  // so the decode built ONE drum row from a twelve-entry kit and the ROM route's Instruments pane listed
  // "INSTRUMENTS (27)" with a single drum row while the same song's `.spc` rip listed 38 with all twelve. Replaying
  // the loader's copy makes the synthesised image agree with the rip, for the bank, the bridge and every probe.
  if (game == SnescartGame::Smrpg || game == SnescartGame::Sd3) {
    const std::uint32_t kitBase = game == SnescartGame::Smrpg ? 0x6Au : 0x75u;
    // SMRPG puts the kit block FIRST at the sequence header; SD3's header has the 8 track pointers first (the same
    // split `decodeSuzukiSpc` reads: kitAt = seqHeader for SMR/SD2, seqHeader + 16 for SD3).
    const std::uint32_t kitStart = static_cast<std::uint32_t>(row.songAram) + (game == SnescartGame::Sd3 ? 16u : 0u);
    std::uint32_t cursor = kitStart;
    for (int entry = 0; entry < 14 && cursor + 5u <= kAramBytes && aram[cursor] < 0x80; ++entry, cursor += 5u) {
      const std::uint8_t noteIndex = aram[cursor];
      const std::uint32_t slot = kitBase + static_cast<std::uint32_t>(noteIndex) * 4u;
      if (slot + 4u > kAramBytes) continue;
      aram[slot + 0] = aram[cursor + 1];  // program
      aram[slot + 1] = aram[cursor + 2];  // pitch key the drum sounds at
      aram[slot + 2] = aram[cursor + 3];  // volume byte
      aram[slot + 3] = aram[cursor + 4];  // pan byte
    }
  }

  // --- the samples: the ROM's own bytes when they verified, else the embedded copy -----------------
  for (const SnescartRomSample& s : row.samples) {
    if (s.length == 0 || s.dirStart + s.length > kAramBytes) continue;
    if (s.romOffset >= 0) {
      if (static_cast<std::size_t>(s.romOffset) + s.length > rom.size()) {
        return failed(base::Code::BadSignature, "a sample slice runs past the end of the ROM");
      }
      std::memcpy(aram + s.dirStart, rom.data() + s.romOffset, s.length);
    } else if (s.embOffset >= 0) {
      if (!need(static_cast<std::uint32_t>(s.embOffset), s.length)) {
        return failed(base::Code::CorruptHeader, "an embedded sample runs past the blob");
      }
      std::memcpy(aram + s.dirStart, blob.data() + s.embOffset, s.length);
    }
  }

  // --- the header -----------------------------------------------------------------------------------
  static constexpr char kSpcSignature[] = "SNES-SPC700 Sound File Data";
  std::memcpy(spc.data(), kSpcSignature, sizeof(kSpcSignature) - 1);
  const std::string title(row.title);
  const std::size_t n = title.size() < 31 ? title.size() : 31;
  std::memcpy(spc.data() + 0x2E, title.data(), n);
  // PC = 0: the synthesised-provenance marker, the same one buildFf5SpcFromRom writes.
  spc[0x25] = 0;
  spc[0x26] = 0;

  // --- the DSP block: the directory page is the one register the readers ask for --------------------
  constexpr std::size_t kDsp = kSpcHeaderBytes + kAramBytes;
  spc[kDsp + 0x5D] = static_cast<std::uint8_t>(row.dirPage >> 8);
  spc[kDsp + 0x0C] = row.masterVolumeL;
  spc[kDsp + 0x1C] = row.masterVolumeR;
  // THE SONG'S OWN ECHO STATE (2026-11-15, the user's "the ROM has no echo state at all?!" round). The driver
  // applies the song's echo config at load - measured from the RUNNING game with the Mesen 2 MCP while the title
  // theme played: EDL 4, EFB 106, EVOL 9, FLG 0x00 (echo write enabled), MVOL 64/64, and the same song's `.spc`
  // rip captures exactly those values (the driver holds them in zero page $64..$66 = `04 6A 09`). A synthesised
  // image never runs that load, so these fields come from the per-song snapshot at generation time; without them
  // the image plans an all-zero echo block and the ROM route plays dry. EON is written live per voice, so the
  // row carries the moment the snapshot captured (named: a static routing seed, like the .spc route's).
  spc[kDsp + 0x7D] = static_cast<std::uint8_t>(row.echoEdl & 0x0F);
  spc[kDsp + 0x0D] = row.echoEfb;
  spc[kDsp + 0x2C] = row.echoEvol;
  spc[kDsp + 0x4D] = row.echoEon;
  spc[kDsp + 0x6C] = row.echoFlg;
  for (std::size_t tap = 0; tap < row.echoFir.size(); ++tap) {
    spc[kDsp + 0x0F + 0x10 * tap] = row.echoFir[tap];
  }

  return {std::move(spc), {}};
}

// ---- THE RESIDENT SOUND-EFFECT BANKS (docs/133/134 Effects tab) ------------------------------------
//
// Measured 2026-10-24 against the corpora (scratch/suzukisnes/sfx_research/): a 256-entry
// (u16 lo, u16 hi) pointer table whose words are ARAM stream starts; the streams themselves are
// verbatim in the cartridge at a fixed delta from ARAM; the boot DIR + BRR block the streams'
// $EA programs select is also in the cartridge (SD2: one contiguous 1521-byte run at ROM
// 0x31AE4 for ARAM $4800; SD3/SMRPG: per-slot ROM hits, no single delta). A wrong image answers
// empty rather than walking foreign bytes.
namespace {

struct SfxDirEnt {
  std::uint16_t start = 0;
  std::uint16_t loop = 0;
  std::int32_t rom = -1;
  std::uint32_t len = 0;
};

struct SfxLayout {
  std::uint32_t tableRom = 0;
  std::uint32_t tableBytes = 0x400;
  std::uint16_t tableAram = 0;
  std::uint32_t streamRomDelta = 0;  // ROM = ARAM + delta for the stream region
  std::uint16_t dirPage = 0;
  const SfxDirEnt* dir = nullptr;
  std::size_t dirCount = 0;
  // Stream walk: operand widths for opcodes >= firstOp, and the end opcodes.
  const std::uint8_t* widths = nullptr;
  std::size_t widthCount = 0;
  std::uint8_t firstOp = 0;
  bool endIsD0 = false;  // true = Suzuki (D0); false = SD2 V3 (FE/FF, and FC/FD are NOT ends)
  std::uint16_t seqHeader = 0;  // where the 8 track pointers live (Suzuki)
  bool kitBeforePointers = false;
};

// SD2: table ROM 0x32139 (ARAM $2C00), streams at delta 0x2F539, DIR page $1900, samples
// $4800+ at ROM 0x31AE4. Command widths are the same 46-byte table the driver uses at $1484.
constexpr std::uint8_t kSd2SfxWidths[] = {
    0x01, 0x02, 0x01, 0x02, 0x02, 0x03, 0x00, 0x03, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x01,
    0x00, 0x00, 0x01, 0x02, 0x01, 0x02, 0x02, 0x01, 0x03, 0x02, 0x02, 0x00, 0x01, 0x00, 0x00,
    0x00};
constexpr SfxDirEnt kSd2SfxDir[] = {
    {0x4800, 0x4800, 203492, 0x5F1}, {0x4824, 0x4824, 203528, 0x5CD},
    {0x4848, 0x4848, 203564, 0x5A9}, {0x486C, 0x4887, 203600, 0x585},
    {0x48AB, 0x48C6, 203663, 0x546}, {0x48D8, 0x48D8, 203708, 0x519},
    {0x48EA, 0x48EA, 203726, 0x507}, {0x48FC, 0x4917, 203744, 0x4F5},
    {0x4B4E, 0x4B69, 204338, 0x2A3}, {0x4C80, 0x4C9B, 204644, 0x171},
    {0x4D61, 0x4D7C, 204869, 0x90},
};

// SD3: table ROM 0x52149 (ARAM $4000), streams at base 0x4E149, DIR page $5E00.
// Operand widths from tools/make_snescart_tables.py SUZUKI_CMD_W['sd3'] (indexed from $C4).
constexpr std::uint8_t kSd3SfxWidths[60] = {
    0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 1, 1,  // C4-CF
    0, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1,  // D0-DF
    1, 0, 1, 1, 2, 2, 0, 1, 2, 2, 0, 0, 1, 1, 0, 0,  // E0-EF
    2, 3, 1, 0, 2, 3, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0,  // F0-FF: F6=0, FC=1, FD=1
};
constexpr SfxDirEnt kSd3SfxDir[] = {
    {0x6000, 0x6000, 473349, 0x24},  {0x6024, 0x6024, -1, 0},
    {0x6036, 0x6051, 473407, 0x2D},  {0x6063, 0x607E, 473454, 0x24},
    {0x6087, 0x60A2, 473492, 0x3F},  {0x60C6, 0x60E1, 473557, 0x36},
    {0x60FC, 0x6117, 473613, 0x51},  {0x614D, 0x6168, 473696, 0x51},
    {0x619E, 0x65FA, 497722, 0x4AD}, {0x664B, 0x6666, 616360, 0x901},
    {0x8EDD, 0x974D, 626746, 0x901}, {0x979E, 0x9969, 628987, 0x901},
};

// SMRPG: table ROM 0x42826 (ARAM $3000), streams at base 0x3F826, DIR page $4600.
// Same common table; F6=1 / FC=3 (make_snescart_tables.py SUZUKI_CMD_W['smrpg']).
constexpr std::uint8_t kSmrSfxWidths[60] = {
    0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 1, 1,  // C4-CF
    0, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1,  // D0-DF
    1, 0, 1, 1, 2, 2, 0, 1, 2, 2, 0, 0, 1, 1, 0, 0,  // E0-EF
    2, 3, 1, 0, 2, 3, 1, 0, 0, 0, 0, 0, 3, 0, 0, 0,  // F0-FF: F6=1, FC=3
};
constexpr SfxDirEnt kSmrSfxDir[] = {
    {0x4800, 0x4800, -1, 0},        {0x4812, 0x482D, 1335318, 0x63},
    {0x4875, 0x4890, 1335419, 0x2D}, {0x48A2, 0x48BD, 1335466, 0x51},
    {0x48F3, 0x49B0, 1335549, 0xC6}, {0x49B9, 0x4AAC, 1335749, 0x144},
    {0x4AFD, 0x4CD1, 1336075, 0x1F8}, {0x4CF5, 0x4DFA, 1336581, 0x132},
    {0x4E27, 0x4FFB, 1336889, 0x1EF}, {0x5016, 0x51D8, 1337386, 0x1C2},
    {0x51D8, 0x587D, 1883838, 0x901}, {0x7146, 0x79B6, 530765, 0x8C1},
};

const SfxLayout* sfxLayoutFor(SnescartGame game) {
  static const SfxLayout kSd2{
      0x32139, 0x400, 0x2C00, 0x2F539, 0x1900,
      kSd2SfxDir, sizeof(kSd2SfxDir) / sizeof(kSd2SfxDir[0]),
      kSd2SfxWidths, sizeof(kSd2SfxWidths), 0xD2,
      /*endIsD0=*/false, /*seqHeader=*/0, /*kitBeforePointers=*/false};
  static const SfxLayout kSd3{
      0x52149, 0x400, 0x4000, 0x4E149, 0x5E00,
      kSd3SfxDir, sizeof(kSd3SfxDir) / sizeof(kSd3SfxDir[0]),
      kSd3SfxWidths, sizeof(kSd3SfxWidths), 0xC4,
      /*endIsD0=*/true, /*seqHeader=*/0x2000, /*kitBeforePointers=*/false};
  static const SfxLayout kSmr{
      0x42826, 0x400, 0x3000, 0x3F826, 0x4600,
      kSmrSfxDir, sizeof(kSmrSfxDir) / sizeof(kSmrSfxDir[0]),
      kSmrSfxWidths, sizeof(kSmrSfxWidths), 0xC4,
      /*endIsD0=*/true, /*seqHeader=*/0x2000, /*kitBeforePointers=*/true};
  switch (game) {
    case SnescartGame::Sd2: return &kSd2;
    case SnescartGame::Sd3: return &kSd3;
    case SnescartGame::Smrpg: return &kSmr;
  }
  return &kSd2;
}

std::uint16_t sfxU16(std::span<const std::uint8_t> p, std::size_t at) {
  if (at + 1 >= p.size()) return 0;
  return static_cast<std::uint16_t>(p[at] | (p[at + 1] << 8));
}

// Walk one SFX stream in the ROM image (streams are at ARAM + streamRomDelta). SD2 ends on
// FE/FF (FC/FD are LoopRestart / IgnoreMasterVolume and carry an operand); Suzuki ends on D0.
// Cap the walk so a width desync cannot drag the whole cartridge.
bool walkSfxRom(std::span<const std::uint8_t> rom, std::uint32_t romAt, const SfxLayout& layout,
                std::size_t* outBytes) {
  if (romAt >= rom.size()) return false;
  std::size_t at = romAt;
  for (int steps = 0; steps < 4096 && at < rom.size(); ++steps) {
    const std::uint8_t op = rom[at];
    if (layout.endIsD0) {
      if (op == 0xD0) {
        *outBytes = at + 1 - romAt;
        return true;
      }
    } else if (op == 0xFE || op == 0xFF) {
      *outBytes = at + 1 - romAt;
      return true;
    }
    std::size_t width = 0;
    if (op >= layout.firstOp) {
      const std::size_t idx = op - layout.firstOp;
      if (idx < layout.widthCount) width = layout.widths[idx];
    } else if (layout.endIsD0 && op / 14 == 13) {
      // Suzuki note-length form: ops $B6..$C3 carry a second operand (make_snescart_tables.py).
      width = 1;
    }
    at += 1 + width;
  }
  return false;
}

}  // namespace

std::vector<SnescartSfxEffect> snescartListSoundEffects(SnescartGame game,
                                                        std::span<const std::uint8_t> rom) {
  std::vector<SnescartSfxEffect> out;
  if (!probeSnescartRom(game, rom)) return out;
  const SfxLayout& layout = *sfxLayoutFor(game);
  if (rom.size() < layout.tableRom + layout.tableBytes) return out;
  const std::span<const std::uint8_t> table = rom.subspan(layout.tableRom, layout.tableBytes);
  // A resident bank must look like one: the populated words land in the stream region the
  // layout names, not somewhere else in a 4 MB image.
  int populated = 0;
  int inRegion = 0;
  for (int id = 0; id < 256; ++id) {
    const std::uint16_t lo = sfxU16(table, static_cast<std::size_t>(4 * id));
    const std::uint16_t hi = sfxU16(table, static_cast<std::size_t>(4 * id + 2));
    if (lo == 0 && hi == 0) continue;
    ++populated;
    const auto inBank = [&](std::uint16_t a) {
      return a >= layout.tableAram && a < layout.tableAram + 0x3000;
    };
    if (inBank(lo) || inBank(hi)) ++inRegion;
  }
  if (populated < 20 || inRegion < populated / 2) return out;

  for (int id = 0; id < 256; ++id) {
    const std::uint16_t lo = sfxU16(table, static_cast<std::size_t>(4 * id));
    const std::uint16_t hi = sfxU16(table, static_cast<std::size_t>(4 * id + 2));
    if (lo == 0 && hi == 0) continue;
    SnescartSfxEffect e;
    e.index = id;
    e.voiceLo = lo;
    e.voiceHi = hi;
    e.romAddress = layout.tableRom + static_cast<std::uint32_t>(4 * id);
    std::size_t bytes = 0;
    const std::uint16_t walkStart = lo != 0 ? lo : hi;
    if (walkStart != 0) {
      const std::uint32_t romAt = static_cast<std::uint32_t>(walkStart) + layout.streamRomDelta;
      if (!walkSfxRom(rom, romAt, layout, &bytes)) {
        e.verified = false;
        e.caveat = "the stream at ARAM $" + std::to_string(walkStart) +
                   " does not walk to the driver's End opcode";
      }
    }
    e.byteLength = bytes;
    out.push_back(std::move(e));
  }
  return out;
}

base::Result<std::vector<std::uint8_t>> buildSnescartSfxSpcFromRom(
    SnescartGame game, int sfxIndex, std::span<const std::uint8_t> rom) {
  auto failed = [](base::Code code, std::string detail) {
    return base::Result<std::vector<std::uint8_t>>{{}, base::Error{code, std::move(detail)}};
  };
  if (!probeSnescartRom(game, rom)) {
    return failed(base::Code::BadSignature,
                  std::string("not the ") + snescartGameName(game) + " ROM this SFX table is valid for");
  }
  const auto effects = snescartListSoundEffects(game, rom);
  const auto found = std::find_if(effects.begin(), effects.end(),
                                  [sfxIndex](const SnescartSfxEffect& e) { return e.index == sfxIndex; });
  if (found == effects.end()) {
    return failed(base::Code::NoSequence,
                  std::string(snescartGameId(game)) + ": no sound effect with index " +
                      std::to_string(sfxIndex) + " in this ROM");
  }
  const SfxLayout& layout = *sfxLayoutFor(game);
  const SnescartTable t = snescartTable(game);
  if (t.driverRom + t.driverLen > rom.size() ||
      rom.size() < layout.tableRom + layout.tableBytes) {
    return failed(base::Code::TooSmall, "the ROM is too small to hold the driver and SFX table");
  }

  std::vector<std::uint8_t> spc(kSpcTotal, 0);
  std::uint8_t* aram = spc.data() + kSpcHeaderBytes;

  // --- the driver image ---------------------------------------------------------------------------
  std::memcpy(aram + t.driverAram, rom.data() + t.driverRom, t.driverLen);

  // --- the resident SFX table and every stream the table can name (so nested jumps resolve) -------
  std::memcpy(aram + layout.tableAram, rom.data() + layout.tableRom, layout.tableBytes);
  for (int id = 0; id < 256; ++id) {
    for (int w = 0; w < 2; ++w) {
      const std::uint16_t a =
          sfxU16(rom.subspan(layout.tableRom, layout.tableBytes),
                 static_cast<std::size_t>(4 * id + 2 * w));
      if (a == 0) continue;
      const std::uint32_t romAt = static_cast<std::uint32_t>(a) + layout.streamRomDelta;
      std::size_t n = 0;
      if (!walkSfxRom(rom, romAt, layout, &n) || n == 0 || a + n > kAramBytes) continue;
      if (romAt + n > rom.size()) continue;
      std::memcpy(aram + a, rom.data() + romAt, n);
    }
  }

  // --- the boot DIR + samples the streams' $EA programs select -------------------------------------
  // Zero the DIR page then write the measured entries (start/loop from the corpus, sample bytes
  // from the cartridge). A slot whose ROM slice did not verify is left empty rather than filled
  // with foreign bytes.
  std::memset(aram + layout.dirPage, 0, 168);
  for (std::size_t i = 0; i < layout.dirCount; ++i) {
    const SfxDirEnt& d = layout.dir[i];
    if (d.start == 0 || d.rom < 0 || d.len == 0) continue;
    if (static_cast<std::size_t>(d.rom) + d.len > rom.size() || d.start + d.len > kAramBytes) continue;
    aram[layout.dirPage + 4 * i] = static_cast<std::uint8_t>(d.start & 0xFF);
    aram[layout.dirPage + 4 * i + 1] = static_cast<std::uint8_t>(d.start >> 8);
    aram[layout.dirPage + 4 * i + 2] = static_cast<std::uint8_t>(d.loop & 0xFF);
    aram[layout.dirPage + 4 * i + 3] = static_cast<std::uint8_t>(d.loop >> 8);
    std::memcpy(aram + d.start, rom.data() + d.rom, d.len);
  }

  // --- the sequence header the probe / decoder reads ------------------------------------------------
  if (game == SnescartGame::Sd2) {
    // V3: the zero-page track array at $0C names the streams. Two distinct in-region pointers
    // are what probeSd2Spc requires; both voices of the effect are placed there.
    auto put = [&](int slot, std::uint16_t addr) {
      aram[0x0C + 2 * slot] = static_cast<std::uint8_t>(addr & 0xFF);
      aram[0x0D + 2 * slot] = static_cast<std::uint8_t>(addr >> 8);
    };
    put(0, found->voiceLo != 0 ? found->voiceLo : found->voiceHi);
    put(1, found->voiceHi != 0 ? found->voiceHi : found->voiceLo);
  } else {
    // Suzuki: eight track pointers at seqHeader, with the drum-kit block on whichever side
    // the version uses (SD3: pointers then kit; SMR: kit then pointers). One non-zero pointer
    // per voice; the rest zero. Kit terminator $FF (this corpus's kits are empty).
    const std::uint16_t hdr = layout.seqHeader;
    if (hdr + 32 < kAramBytes) {
      std::memset(aram + hdr, 0, 32);
      if (layout.kitBeforePointers) {
        aram[hdr] = 0xFF;  // kit terminator
        aram[hdr + 1] = found->voiceLo != 0 ? static_cast<std::uint8_t>(found->voiceLo & 0xFF) : 0;
        aram[hdr + 2] = found->voiceLo != 0 ? static_cast<std::uint8_t>(found->voiceLo >> 8) : 0;
        aram[hdr + 3] = found->voiceHi != 0 ? static_cast<std::uint8_t>(found->voiceHi & 0xFF) : 0;
        aram[hdr + 4] = found->voiceHi != 0 ? static_cast<std::uint8_t>(found->voiceHi >> 8) : 0;
      } else {
        aram[hdr + 0] = found->voiceLo != 0 ? static_cast<std::uint8_t>(found->voiceLo & 0xFF) : 0;
        aram[hdr + 1] = found->voiceLo != 0 ? static_cast<std::uint8_t>(found->voiceLo >> 8) : 0;
        aram[hdr + 2] = found->voiceHi != 0 ? static_cast<std::uint8_t>(found->voiceHi & 0xFF) : 0;
        aram[hdr + 3] = found->voiceHi != 0 ? static_cast<std::uint8_t>(found->voiceHi >> 8) : 0;
        aram[hdr + 16] = 0xFF;  // kit terminator after the eight pointers
      }
    }
  }

  // --- header + DSP --------------------------------------------------------------------------------
  static constexpr char kSpcSignature[] = "SNES-SPC700 Sound File Data";
  std::memcpy(spc.data(), kSpcSignature, sizeof(kSpcSignature) - 1);
  char title[32];
  std::snprintf(title, sizeof title, "SFX %02X", sfxIndex);
  std::memcpy(spc.data() + 0x2E, title, std::strlen(title));
  spc[0x25] = 0;
  spc[0x26] = 0;
  constexpr std::size_t kDsp = kSpcHeaderBytes + kAramBytes;
  spc[kDsp + 0x5D] = static_cast<std::uint8_t>(layout.dirPage >> 8);
  spc[kDsp + 0x0C] = 0x7F;
  spc[kDsp + 0x1C] = 0x7F;

  (void)t;
  return {std::move(spc), {}};
}

}  // namespace akseq::codec::snes
