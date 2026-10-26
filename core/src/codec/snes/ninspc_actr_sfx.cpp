// Akao Sequencer — the ActRaiser cartridge sound-effect reader implementation.
// See the header for the contract; docs/132 §9.2 is the round's record.
//
// THE MEASUREMENTS THIS FILE RESTS ON (2026-10-25, against the stock USA images and the 34 `.spc`
// fixtures; every one of them was replayed through the probes in `scratch/nspc_rom/actr_sfx/`):
//
// 1. THE SOUND-EFFECT BANK IS A RESIDENT, VERBATIM UPLOAD (ActRaiser 1 AND ActRaiser 2 — the
//    previous round had only found ActRaiser 2's not at all). The game copies its data to the APU
//    as a script of `[length16][dest16][payload]` blocks, and two of those blocks carry the SFX
//    banks:
//      ActRaiser 1: script block at ROM 0x032C68, length 0x068B, ARAM dest $2400
//                   (payload 0x032C6C..0x0332F6; 39 stream entries after the header word)
//      ActRaiser 2: script block at ROM 0x0E30EF, length 0x06FE, ARAM dest $1400
//                   (payload 0x0E30F3..0x0E37F0; 39 stream entries after the header word)
//    The bank content is byte-identical in all 19 / 15 fixtures, so the fixtures confirm the ROM
//    payload rather than supplying it.
//
// 2. THE BANK'S OWN TABLE: word i (ARAM `dest + 2*i`) is the ARAM address of effect i's stream.
//    Word 0 is a HEADER pointing at `dest+2` (the table itself), not an effect — the driver's
//    start routine reads `$2401+X` / `$2400+X` with X = 2*id, so id 0 would index the header; the
//    header's walk does not represent an effect (it walks *through* the table and ends inside
//    effect 1's stream in ActRaiser 1, and hits vcmd $FF in ActRaiser 2 — proof, not a guess).
//    Ids 1..39 are real streams: all 39 walk to $00 with the Standard vcmd widths and carry 1..96
//    notes each, in BOTH games. Turned into the driver code: ActRaiser 1's start routine at
//    $0E14 (`asl a; cmp a,#$4E; bcc; a=#$0E`) accepts ids < 39; ActRaiser 2's `$0E73` has no
//    clamp. The listing therefore reports the driver's table indexes 1..39.
//
// 3. THE STREAM LANGUAGE IS THE STANDARD VCMD SET, unchanged: the effects open with the music
//    driver's own commands ($FA percussion patch base, $E0 program change, $E7 tempo, $ED volume,
//    …) and use the note-param/note/tie/rest bytes exactly as songs do. No translation exists and
//    none is wanted — the ordinary `decodeNinSpcSpc` reads them. (Measured: no stream contains the
//    pattern-loop $EF, so a linear walk is authoritative for the row lengths too.)
//
// 4. THE SFX PATH'S PROGRAM MAPPING ($E0 handler, proof from the driver code):
//    ActRaiser 1: BGM adds `[$11FF]` (=12) to a melodic program and `$5F` to a percussion slot;
//      the SFX branch (`$34 != 0`) adds NEITHER — program = byte, percussion slot = byte-$CA+$39.
//      All 39 effects use $E0 programs 0..11 and no percussion notes, so the synthetic snapshot
//      models the SFX state by setting $34=$FF (faithful flag), $39=0, $5F=0 and $11FF=0: the
//      decoder's program resolver then produces exactly the SFX path's numbers (byte + 0, and
//      slot + 0). Nothing is approximated; the state is transcribed into the terms the decoder
//      reads.
//    ActRaiser 2: BGM maps through an ARAM lookup at $0FE0; the SFX branch BYPASSES the lookup, so
//      again program = byte. The decoder always applies the lookup, so the synthetic snapshot
//      writes an IDENTITY lookup at $0FE0..$0FFF (the space below the DIR page): program p maps to
//      p for p < 0x20, which covers the 0..11 the effects name. Every 39 effects use 0..11.
//
// 5. THE INSTRUMENT TABLE: the boot script uploads 0x48 bytes (12 six-byte slots) to $2E00 /
//    $1200; those are exactly the drum instruments the effects name (their SRCNs are 0..11), so
//    the synthetic snapshot keeps that block and leaves the per-song slots above it as the game
//    leaves them (the game writes them per song from the song script).
//
// 6. THE SAMPLE BANK is rebuilt from the cartridge without hardcoded offsets:
//      - the boot script's DIR block (`[len 0x30][dest $2C00/$1000]`) gives the 12 sample starts
//        and loop points the DSP page holds at boot;
//      - the BRR record chain `[len16][body]` whose first 8 lengths equal the DIR start deltas is
//        found by scan (ActRaiser 1: ROM 0x040000; ActRaiser 2: ROM 0x0B8000);
//      - the sample-order table (byte k = the chain record that fills DIR sample k) is found by
//        scan as the UNIQUE 12-byte window whose record lengths match every DIR delta — measured
//        unique in both images (A1 `[0,1,2,3,4,5,6,7,8,14,9,10]` at ROM 0x033333, A2 `[0..11]` at
//        ROM 0x0E382A). A1's order is why a naive "records are in sample order" copy would be
//        wrong for sample 9.
//      - replaying that table reproduces the fixture's resident sample bank BYTE FOR BYTE in both
//        games (probe_order.py), which is the acceptance evidence for this half.
//
// WHAT THE SYNTHETIC SNAPSHOT IS: the APU image the driver runs for ONE effect — driver block,
// boot blocks, the whole SFX bank at its own address (so any pattern-loop destinations inside the
// bank stay valid), the samples the effects' instruments need, the SFX-path zero-page state, and a
// one-section synthetic song whose track 0 points at the effect's own ARAM stream. The ordinary
// N-SPC snapshot path (`decodeNinSpcSpc` + bank + bridge + playback) then treats it exactly like a
// song, which is the delivery form `ninspc_smw_sfx.h` established.

#include "akseq/codec/snes/ninspc_actr_sfx.h"

#include "akseq/codec/snes/ninspc_spc.h"

#include "akseq/base/error.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::snes {
namespace {

constexpr std::size_t kAramSize = 0x10000;
constexpr std::size_t kSpcHeaderSize = 0x100;
constexpr std::size_t kDspSize = 0x80;
constexpr std::size_t kApuImageSize = kSpcHeaderSize + kAramSize + kDspSize;
constexpr std::size_t kZeroPageEnd = 0x0100;
constexpr std::size_t kStackPageEnd = 0x0200;

// The Standard N-SPC vcmd operand widths ($E0-$FA), docs/132 §2.3 — the same table the decoder
// uses. Kept local because the walker only needs to know where each command ends.
constexpr std::array<std::uint8_t, 27> kVcmdWidth = {
    0x01, 0x01, 0x02, 0x03, 0x00, 0x01, 0x02, 0x01, 0x02, 0x01, 0x01, 0x03, 0x00, 0x01,
    0x02, 0x03, 0x01, 0x03, 0x03, 0x00, 0x01, 0x03, 0x00, 0x03, 0x03, 0x03, 0x01};

[[nodiscard]] bool read16(std::span<const std::uint8_t> bytes, std::size_t at,
                          std::uint16_t* out) noexcept {
    if (at + 1 >= bytes.size()) return false;
    *out = static_cast<std::uint16_t>(bytes[at] | (bytes[at + 1] << 8));
    return true;
}

// One walk of an effect stream: where it ends and how many notes it sounds. `ok` is the acceptance
// gate for a table entry; the same shape the decoder applies (param/note/tie/rest/percussion/vcmd
// widths from the Standard table, $00 ends the track).
struct StreamWalk {
    bool ok = false;
    std::size_t end = 0;
    std::size_t notes = 0;
    std::string why;
};

[[nodiscard]] StreamWalk walkStream(std::span<const std::uint8_t> bytes, std::size_t at) {
    StreamWalk walk;
    std::size_t budget = 100000;
    while (budget > 0) {
        --budget;
        if (at >= bytes.size()) {
            walk.why = "ran past the block without an end byte";
            return walk;
        }
        const std::uint8_t op = bytes[at];
        if (op == 0x00) {
            walk.ok = true;
            walk.end = at;
            return walk;
        }
        if (op < 0x80) {
            ++at;  // note param: duration, plus an optional rate/velocity byte
            if (at < bytes.size() && bytes[at] <= 0x7f) ++at;
        } else if (op <= 0xc7) {
            ++walk.notes;  // note
            ++at;
        } else if (op == 0xc8 || op == 0xc9) {
            ++at;  // tie / rest
        } else if (op <= 0xdf) {
            ++walk.notes;  // percussion note
            ++at;
        } else {
            const std::size_t v = static_cast<std::size_t>(op) - 0xe0;
            if (v >= kVcmdWidth.size()) {
                walk.why = "unknown vcmd byte";
                return walk;
            }
            at += 1 + kVcmdWidth[v];
        }
    }
    walk.why = "no end byte within the event budget";
    return walk;
}

// ---- the cartridge's APU upload script: [length16][dest16][payload] -----------------------------
//
// MEASURED: the game's SNES code walks this format to copy the driver, the boot data and each song
// to the APU. Blocks are NOT 2-aligned — a 0x68B payload leaves the next descriptor on an odd
// offset — so every scan here steps one byte. The payloads are verbatim.
struct Block {
    std::uint32_t desc = 0;
    std::uint32_t payload = 0;
    std::size_t length = 0;
    std::uint16_t dest = 0;
};

[[nodiscard]] bool readBlock(std::span<const std::uint8_t> rom, std::size_t desc,
                             std::size_t minLength, std::size_t maxLength, Block* out) {
    if (desc + 4 > rom.size()) return false;
    std::uint16_t length = 0;
    std::uint16_t dest = 0;
    if (!read16(rom, desc, &length) || !read16(rom, desc + 2, &dest)) return false;
    if (length < minLength || length > maxLength) return false;
    if (desc + 4 + length > rom.size()) return false;
    out->desc = static_cast<std::uint32_t>(desc);
    out->payload = static_cast<std::uint32_t>(desc + 4);
    out->length = length;
    out->dest = dest;
    return true;
}

// ---- the driver image -------------------------------------------------------------------------
//
// The driver is copied to ARAM $0400 (both games; docs/132 §2.1). Its descriptor is the script
// block with dest $0400 — ActRaiser 1 `4D 0B 00 04` (len $0B4D) at ROM 0x011ACD, ActRaiser 2
// `73 0B 00 04` (len $0B73) at ROM 0x00D177. The probe below is the acceptance: the block must
// carry patterns `probeNinSpcSpc` recognises AS THE REQUESTED PROFILE, so a foreign image cannot
// pass by coincidence.
struct DriverImage {
    Block block;
    NinSpcProbe probe;
};

// The driver's own instrument-table address, read where its $E0 handler computes it:
// `mov y,#6; mul ya; movw $14,ya; clrc; adc #lo,$14; adc #hi,$15` — the two immediate bytes spell
// the table address. The shared probe also applies a "first word empty => table starts one slot in"
// rule that assumes a POPULATED ARAM; this reader resolves the address from the code alone, so a
// partial image (driver bytes only, needed to identify the game) cannot shift it. Measured: A1
// $2E00, A2 $1200 — the same answer the full fixture probes give.
[[nodiscard]] bool findInstrumentTableAddress(std::span<const std::uint8_t> driverImage,
                                              std::uint16_t* out) {
    constexpr std::array<std::uint8_t, 12> kPattern = {
        0x8d, 0x06, 0xcf, 0xda, 0x10, 0x60, 0x98, 0x00, 0x10, 0x98, 0x00, 0x11};
    constexpr std::array<bool, 12> kExact = {true,  true,  true, true,  false, true,
                                             true,  false, false, true, false, false};
    for (std::size_t i = 0; i + kPattern.size() <= driverImage.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < kPattern.size(); ++j) {
            if (kExact[j] && driverImage[i + j] != kPattern[j]) {
                ok = false;
                break;
            }
        }
        if (ok) {
            *out = static_cast<std::uint16_t>(driverImage[i + 7] |
                                              (driverImage[i + 10] << 8));
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool findDriverImage(std::span<const std::uint8_t> rom, NinSpcProfile profile,
                                   DriverImage* out) {
    for (std::size_t at = 0; at + 4 <= rom.size(); ++at) {
        Block block;
        if (!readBlock(rom, at, 0x400, 0x2000, &block)) continue;
        if (block.dest != 0x0400) continue;
        std::vector<std::uint8_t> aram(kAramSize, 0);
        std::memcpy(aram.data() + 0x0400, rom.data() + block.payload, block.length);
        NinSpcProbe probe = probeNinSpcSpc(aram);
        if (!probe.isNinSpc || probe.profile != profile) continue;
        // The partial image has zeros where the populated game has its boot data, and the shared
        // probe's "empty first slot" rule would then shift the instrument table by four bytes.
        // Resolve it from the driver code instead; the full synthetic image re-probes to the same
        // address, so the decode and the bank agree.
        std::uint16_t instrTableAram = 0;
        if (!findInstrumentTableAddress(rom.subspan(block.payload, block.length),
                                        &instrTableAram)) {
            continue;
        }
        probe.instrTableAram = instrTableAram;
        out->block = block;
        out->probe = probe;
        return true;
    }
    return false;
}

// The DSP DIR page the driver itself selects: its init code contains `mov A,#imm; mov Y,#$5D;
// call …` (ActRaiser 1 ARAM $0421 `E8 2C 8D 5D 3F`; ActRaiser 2 $042A `E8 10 8D 5D 3F`), and the
// DSP's $5D register names the sample directory page as imm<<8. Reading it from the code keeps the
// page derivable instead of hardcoded.
[[nodiscard]] bool findDirPage(std::span<const std::uint8_t> driverImage, std::uint16_t* page) {
    for (std::size_t i = 0; i + 5 <= driverImage.size(); ++i) {
        if (driverImage[i] == 0xe8 && driverImage[i + 2] == 0x8d && driverImage[i + 3] == 0x5d &&
            driverImage[i + 4] == 0x3f) {
            *page = static_cast<std::uint16_t>(driverImage[i + 1]) << 8;
            return true;
        }
    }
    return false;
}

// ---- the boot script's instrument table --------------------------------------------------------
//
// Twelve six-byte Standard slots (SRCN, ADSR1, ADSR2, GAIN, pitchHi, pitchLo) at $2E00 / $1200.
// The effects name exactly these programs (0..11) and the per-song slots above them are written by
// each song script, so this is the block the SFX path runs on.
[[nodiscard]] bool instrumentSlotsLookReal(std::span<const std::uint8_t> payload) {
    if (payload.size() < 0x48 || payload.size() > 0x300) return false;
    const std::size_t slots = payload.size() / 6;
    std::size_t used = 0;
    for (std::size_t slot = 0; slot < slots; ++slot) {
        const std::size_t at = slot * 6;
        const std::uint8_t srcn = payload[at];
        if (srcn == 0xff) continue;
        if (srcn > 0x40) return false;
        if (payload[at + 1] == 0 && payload[at + 3] == 0) return false;
        ++used;
    }
    return used >= 8;
}

[[nodiscard]] bool findInstrumentBlock(std::span<const std::uint8_t> rom,
                                       std::uint16_t instrTableAram, Block* out) {
    for (std::size_t at = 0; at + 4 <= rom.size(); ++at) {
        Block block;
        if (!readBlock(rom, at, 0x30, 0x300, &block)) continue;
        if (block.dest != instrTableAram) continue;
        if (!instrumentSlotsLookReal(rom.subspan(block.payload, block.length))) continue;
        *out = block;
        return true;
    }
    return false;
}

// ---- the sound-effect bank ---------------------------------------------------------------------
//
// `dest` is the ARAM address the driver's SFX start routine indexes. The table's word 0 is a
// header pointing at `dest+2`; the table ends where the first stream begins, which is also the
// table's smallest entry value — that equality is the structural check that tells a real bank from
// a coincidental run of words. Every entry after the header must walk to $00 and sound a note.
struct SfxEntry {
    int index = 0;
    std::uint16_t addr = 0;
    std::size_t length = 0;  // bytes from the stream start through its $00
    std::size_t notes = 0;
};

struct SfxBank {
    Block block;
    std::vector<SfxEntry> entries;
};

[[nodiscard]] bool sfxBankLooksReal(std::span<const std::uint8_t> rom, const Block& block,
                                    SfxBank* out) {
    const std::span<const std::uint8_t> payload = rom.subspan(block.payload, block.length);
    if (payload.size() < 0x100) return false;
    std::uint16_t header = 0;
    if (!read16(payload, 0, &header)) return false;
    if (header != static_cast<std::uint16_t>(block.dest + 2u)) return false;
    const std::uint32_t destEnd =
        static_cast<std::uint32_t>(block.dest) + static_cast<std::uint32_t>(block.length);
    // Walk the entry words until the first word that does not point INTO the block: that is where
    // the table ends and the streams begin.
    std::uint32_t firstStream = 0xffffffffu;
    std::size_t entryWords = 0;
    for (std::size_t i = 1;; ++i) {
        std::uint16_t word = 0;
        if (!read16(payload, i * 2, &word)) break;
        if (word < static_cast<std::uint32_t>(block.dest) + 4u || word >= destEnd) break;
        if (word < firstStream) firstStream = word;
        ++entryWords;
        if (entryWords > 0x100) return false;
    }
    if (firstStream == 0xffffffffu || firstStream < block.dest) return false;
    const std::size_t tableWords = (firstStream - block.dest) / 2u;
    // The header word plus the entries, and nothing else, before the first stream.
    if (tableWords != entryWords + 1u) return false;
    if (tableWords < 2 || tableWords > 0x80) return false;
    std::vector<SfxEntry> entries;
    entries.reserve(tableWords - 1);
    for (std::size_t i = 1; i < tableWords; ++i) {
        std::uint16_t addr = 0;
        if (!read16(payload, i * 2, &addr)) return false;
        const std::size_t relative = addr - block.dest;
        const StreamWalk walk = walkStream(payload, relative);
        if (!walk.ok || walk.notes == 0) return false;
        SfxEntry entry;
        entry.index = static_cast<int>(i);
        entry.addr = addr;
        entry.length = walk.end - relative + 1;
        entry.notes = walk.notes;
        entries.push_back(entry);
    }
    out->block = block;
    out->entries = std::move(entries);
    return true;
}

// The driver's own references to the SFX bank's base: `mov A, $xxxx+X` (opcode F5) followed by the
// table address. ActRaiser 1's start routine reads `$2401+X` / `$2400+X`, ActRaiser 2's `$1401+X` /
// `$1400+X`; only the even one is the table's base, and the bank validation then proves it.
[[nodiscard]] std::vector<std::uint16_t> driverTableCandidates(
    std::span<const std::uint8_t> driverImage) {
    std::vector<std::uint16_t> out;
    for (std::size_t i = 0; i + 2 < driverImage.size(); ++i) {
        if (driverImage[i] != 0xf5) continue;
        const std::uint16_t addr =
            static_cast<std::uint16_t>(driverImage[i + 1] | (driverImage[i + 2] << 8));
        if (addr >= 0x1000 && addr <= 0x7f00) out.push_back(addr);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

[[nodiscard]] bool findSfxBank(std::span<const std::uint8_t> rom,
                               std::span<const std::uint8_t> driverImage, SfxBank* out) {
    const std::vector<std::uint16_t> candidates = driverTableCandidates(driverImage);
    if (candidates.empty()) return false;
    for (std::size_t at = 0; at + 4 <= rom.size(); ++at) {
        Block block;
        if (!readBlock(rom, at, 0x100, 0x1000, &block)) continue;
        if (std::find(candidates.begin(), candidates.end(), block.dest) == candidates.end()) {
            continue;
        }
        if (sfxBankLooksReal(rom, block, out)) return true;
    }
    return false;
}

// ---- everything a build needs, probed once ----------------------------------------------------
struct SfxCart {
    NinSpcProfile profile = NinSpcProfile::Unknown;
    DriverImage driver;
    std::uint16_t dirPage = 0;
    Block instrumentBlock;
    SfxBank bank;
};

[[nodiscard]] base::Result<SfxCart> probeCart(std::span<const std::uint8_t> rom,
                                              NinSpcProfile profile) {
    base::Result<SfxCart> result;
    if (profile != NinSpcProfile::QuintetActR && profile != NinSpcProfile::QuintetActR2) {
        result.error = {base::Code::UnsupportedVersion,
                        "the ActRaiser sound-effect reader only serves the ActRaiser 1 / ActRaiser 2 "
                        "profiles"};
        return result;
    }
    SfxCart cart;
    cart.profile = profile;
    if (!findDriverImage(rom, profile, &cart.driver)) {
        result.error = {base::Code::UnsupportedVersion,
                        std::string("no ") + ninSpcProfileName(profile) +
                            " driver block was found in the cartridge (the game's APU upload "
                            "script was not located)"};
        return result;
    }
    const std::span<const std::uint8_t> driverImage =
        rom.subspan(cart.driver.block.payload, cart.driver.block.length);
    if (!findDirPage(driverImage, &cart.dirPage)) {
        result.error = {base::Code::UnsupportedVersion,
                        "the driver's DSP DIR-page init was not found; the sample directory page "
                        "is not derivable from this image"};
        return result;
    }
    if (!findInstrumentBlock(rom, cart.driver.probe.instrTableAram, &cart.instrumentBlock)) {
        result.error = {base::Code::UnsupportedVersion,
                        "the boot script's instrument table was not found in the cartridge"};
        return result;
    }
    if (!findSfxBank(rom, driverImage, &cart.bank)) {
        result.error = {base::Code::UnsupportedVersion,
                        "the sound-effect bank the driver's table indexes was not found in the "
                        "cartridge (the game's upload script or the bank layout is not one this "
                        "build reads; docs/132 section 9.2)"};
        return result;
    }
    result.value = std::move(cart);
    return result;
}

// ---- the sample bank, rebuilt from the cartridge ----------------------------------------------
//
// The boot script uploads the DSP DIR page (12 entries: start + loop words) and then the samples
// themselves are streamed from a BRR record chain `[length16][body]`. The chain's record order is
// NOT the sample order (ActRaiser 1 stores sample 9 at chain record 14), so the game carries an
// ORDER TABLE: byte k is the chain record that fills DIR sample k. It is located as the unique
// 12-byte window whose record lengths match every DIR start delta — measured unique in both
// cartridges, and replaying it reproduces the fixtures' resident sample bank byte for byte.
struct DirSample {
    std::uint16_t start = 0;
    std::uint16_t loop = 0;
};

struct SampleRecord {
    std::uint32_t body = 0;
    std::size_t length = 0;
};

struct SamplePlan {
    std::uint32_t chainRom = 0;
    std::vector<std::uint16_t> order;
    std::vector<SampleRecord> records;  // indexed by chain record: body ROM offset + length
    std::size_t copiedBytes = 0;
};

[[nodiscard]] bool dirPayloadLooksReal(std::span<const std::uint8_t> payload,
                                       std::vector<DirSample>* out) {
    if (payload.size() < 0x20 || payload.size() % 4 != 0) return false;
    out->clear();
    for (std::size_t i = 0; i + 4 <= payload.size(); i += 4) {
        std::uint16_t start = 0;
        std::uint16_t loop = 0;
        if (!read16(payload, i, &start) || !read16(payload, i + 2, &loop)) return false;
        if (start == 0xffff) break;
        if (start < 0x0100 || loop < start) return false;
        out->push_back(DirSample{start, loop});
    }
    if (out->size() < 9) return false;
    for (std::size_t k = 0; k + 1 < out->size(); ++k) {
        if ((*out)[k + 1].start <= (*out)[k].start) return false;
        const std::uint32_t distance =
            static_cast<std::uint32_t>((*out)[k + 1].start) - (*out)[k].start;
        const std::uint32_t loopOffset = static_cast<std::uint32_t>((*out)[k].loop) - (*out)[k].start;
        if (loopOffset != 0 && loopOffset > distance) return false;
    }
    return true;
}

[[nodiscard]] bool findDirBlocks(std::span<const std::uint8_t> rom, std::uint16_t dirPage,
                                 std::vector<Block>* out) {
    for (std::size_t at = 0; at + 4 <= rom.size(); ++at) {
        Block block;
        if (!readBlock(rom, at, 0x20, 0x100, &block)) continue;
        if (block.dest != dirPage) continue;
        std::vector<DirSample> candidate;
        if (!dirPayloadLooksReal(rom.subspan(block.payload, block.length), &candidate)) continue;
        out->push_back(block);
    }
    return !out->empty();
}

[[nodiscard]] bool deriveSamplePlan(std::span<const std::uint8_t> rom,
                                    const std::vector<DirSample>& samples, SamplePlan* out,
                                    std::string* why) {
    const std::size_t sampleCount = samples.size();
    if (sampleCount < 9) {
        *why = "the boot DIR page has fewer than 9 samples";
        return false;
    }
    std::vector<std::uint32_t> deltas(sampleCount - 1);
    for (std::size_t k = 0; k + 1 < sampleCount; ++k) {
        deltas[k] = static_cast<std::uint32_t>(samples[k + 1].start) - samples[k].start;
    }
    // THE CHAIN: [length16][body] records. Find the first run whose first 8 lengths are the DIR
    // start deltas (ActRaiser 1 diverges after record 8 — sample 9 lives later in the chain — so a
    // full-prefix search would miss it; 8 is enough to be unique in the 1 MiB / 1.5 MiB images).
    const std::size_t need = std::min<std::size_t>(8, deltas.size());
    std::uint32_t chain = 0xffffffffu;
    for (std::size_t p = 0; p + 2 <= rom.size(); ++p) {
        std::uint16_t first = 0;
        if (!read16(rom, p, &first) || first != deltas[0]) continue;
        std::size_t at = p;
        std::size_t matched = 0;
        for (const std::uint32_t delta : deltas) {
            std::uint16_t length = 0;
            if (!read16(rom, at, &length) || length != delta) break;
            ++matched;
            at = at + 2 + length;
        }
        if (matched >= need) {
            chain = static_cast<std::uint32_t>(p);
            break;
        }
    }
    if (chain == 0xffffffffu) {
        *why = "the BRR record chain whose lengths match the DIR page was not found";
        return false;
    }
    std::vector<SampleRecord> records;
    std::size_t at = chain;
    for (int guard = 0; guard < 128; ++guard) {
        std::uint16_t length = 0;
        if (!read16(rom, at, &length)) break;
        if (length == 0 || length % 9 != 0) break;  // BRR blocks are 9 bytes
        if (at + 2 + length > rom.size()) break;
        records.push_back(SampleRecord{static_cast<std::uint32_t>(at + 2), length});
        at = at + 2 + length;
    }
    if (records.size() < samples.size()) {
        *why = "the BRR record chain is shorter than the DIR page";
        return false;
    }
    // THE ORDER TABLE: the unique 12-byte window whose records match every DIR delta.
    std::size_t tableAt = 0;
    std::size_t candidateCount = 0;
    for (std::size_t p = 0; p + sampleCount <= rom.size(); ++p) {
        bool ok = true;
        for (std::size_t k = 0; k < sampleCount; ++k) {
            const std::size_t record = rom[p + k];
            if (record >= records.size()) {
                ok = false;
                break;
            }
            if (k < deltas.size() && records[record].length != deltas[k]) {
                ok = false;
                break;
            }
        }
        if (!ok) continue;
        ++candidateCount;
        if (candidateCount == 1) {
            tableAt = p;
        } else {
            break;  // more than one is ambiguous; refuse rather than pick
        }
    }
    if (candidateCount != 1) {
        *why = candidateCount == 0 ? "the sample order table was not found"
                                   : "the sample order table is ambiguous in this image";
        return false;
    }
    out->chainRom = chain;
    out->order.assign(rom.begin() + static_cast<std::ptrdiff_t>(tableAt),
                      rom.begin() + static_cast<std::ptrdiff_t>(tableAt + sampleCount));
    out->records = std::move(records);
    out->copiedBytes = 0;
    for (std::size_t k = 0; k < sampleCount; ++k) {
        const SampleRecord& record = out->records[out->order[k]];
        out->copiedBytes += record.length;
    }
    return true;
}

// ---- the synthetic snapshot -------------------------------------------------------------------

struct Interval {
    std::size_t lo = 0;
    std::size_t hi = 0;
};

void addInterval(std::vector<Interval>* list, std::size_t lo, std::size_t hi) {
    if (lo < hi) list->push_back(Interval{lo, hi});
}

// Pick a free ARAM gap for the synthetic playlist and section. The section must sit BELOW every
// effect stream because `looksLikeSection` requires each track pointer to be above its header
// (`ninspc_spc.cpp`); the playlist must sit inside the same gap, with a little zero padding before
// it so the locator's backward step stops at once.
[[nodiscard]] bool chooseSongHome(const std::vector<Interval>& occupied, std::size_t highestTrack,
                                  std::size_t* playlist, std::size_t* section) {
    std::vector<Interval> sorted = occupied;
    std::sort(sorted.begin(), sorted.end(),
              [](const Interval& a, const Interval& b) { return a.lo < b.lo; });
    std::vector<Interval> merged;
    for (const Interval& span : sorted) {
        if (!merged.empty() && span.lo <= merged.back().hi) {
            merged.back().hi = std::max(merged.back().hi, span.hi);
        } else {
            merged.push_back(span);
        }
    }
    std::size_t cursor = kStackPageEnd;
    for (const Interval& span : merged) {
        if (span.lo > cursor) {
            const std::size_t gapLo = cursor;
            const std::size_t gapHi = std::min(span.lo, highestTrack);
            if (gapHi > gapLo && gapHi - gapLo >= 0x40) {
                const std::size_t candidatePlaylist = gapLo + 4;
                const std::size_t candidateSection = candidatePlaylist + 0x10;
                if (candidateSection + 16 <= gapHi) {
                    *playlist = candidatePlaylist;
                    *section = candidateSection;
                    return true;
                }
            }
        }
        cursor = std::max(cursor, span.hi);
    }
    if (highestTrack > cursor && highestTrack - cursor >= 0x40) {
        const std::size_t candidatePlaylist = cursor + 4;
        const std::size_t candidateSection = candidatePlaylist + 0x10;
        if (candidateSection + 16 <= highestTrack) {
            *playlist = candidatePlaylist;
            *section = candidateSection;
            return true;
        }
    }
    return false;
}

[[nodiscard]] base::Result<std::vector<std::uint8_t>> assembleSfxImage(
    std::span<const std::uint8_t> rom, const SfxCart& cart, const Block& dirBlock,
    const std::vector<DirSample>& samples, const SamplePlan& plan, const SfxEntry& entry) {
    base::Result<std::vector<std::uint8_t>> result;

    std::vector<std::uint8_t> spc(kApuImageSize, 0);
    // The SPC container header, exactly as the SMW cartridge route writes it (`ninspc_rom.cpp`):
    // the signature, the 0x1A marker, and zeros everywhere the readers do not fill.
    std::memcpy(spc.data(), "SNES-SPC700 Sound File Data v0.30", 33);
    spc[0x21] = 0x1a;
    spc[0x22] = 0x1a;
    spc[0x23] = 0x1a;
    // THE EXECUTION STATE, so the image actually BOOTS (2026-10-25 follow-up, the user's "why aren't
    // you extracting them to SPC and using Mesen"). An `.spc` is a snapshot: a player resumes the CPU
    // at the header's PC with its A/X/Y/PSW/SP — leaving those zero started the SPC at address 0 and
    // every emitted oracle was silent (a 10 s Mesen capture of this image showed only the static DSP
    // block's MVOL/DIR, no writes, no KON). The header layout is measured from the fixtures
    // (`FF4SNES/*.spc` all sit at PC $10ED with SP $CD; `ActRaiser 01 Opening.spc` at PC $045A, SP
    // $CF): 0x24 is the constant $1E, 0x25/0x26 = PC, 0x27 = A, 0x28 = X, 0x29 = Y, 0x2A = PSW,
    // 0x2B = SP. PC $0400 is the driver's own reset entry, which initializes the zero page, the DSP
    // and the SPC timers itself.
    spc[0x24] = 0x1e;
    spc[0x25] = 0x00;  // PC low  = $0400
    spc[0x26] = 0x04;  // PC high
    spc[0x27] = 0x00;  // A
    spc[0x28] = 0x00;  // X
    spc[0x29] = 0x00;  // Y
    spc[0x2a] = 0x00;  // PSW
    spc[0x2b] = 0xcf;  // SP (the driver's own reset set the same value)
    std::span<std::uint8_t> aram(spc.data() + kSpcHeaderSize, kAramSize);
    std::span<std::uint8_t> dsp(spc.data() + kSpcHeaderSize + kAramSize, kDspSize);

    auto copyBlock = [&](const Block& block) {
        if (block.dest + block.length > kAramSize) return false;
        std::memcpy(aram.data() + block.dest, rom.data() + block.payload, block.length);
        return true;
    };
    if (!copyBlock(cart.driver.block)) {
        result.error = {base::Code::CorruptHeader, "the driver block does not fit in ARAM"};
        return result;
    }
    if (!copyBlock(cart.instrumentBlock)) {
        result.error = {base::Code::CorruptHeader, "the instrument table block does not fit in ARAM"};
        return result;
    }
    if (!copyBlock(dirBlock)) {
        result.error = {base::Code::CorruptHeader, "the DIR page block does not fit in ARAM"};
        return result;
    }
    if (!copyBlock(cart.bank.block)) {
        result.error = {base::Code::CorruptHeader, "the sound-effect bank does not fit in ARAM"};
        return result;
    }

    // THE SAMPLE BANK, replayed through the order table: sample k lands at the DIR page's start
    // address and its bytes are the chain record the order table names. Copied last, exactly where
    // the game leaves it, so a block overlap behaves like the captured image does.
    std::size_t sampleEnd = 0;
    for (std::size_t k = 0; k < samples.size(); ++k) {
        const SampleRecord& record = plan.records[plan.order[k]];
        const std::size_t start = samples[k].start;
        if (start + record.length > kAramSize) {
            result.error = {base::Code::CorruptHeader,
                            "sample " + std::to_string(k) + " does not fit in ARAM"};
            return result;
        }
        std::memcpy(aram.data() + start, rom.data() + record.body, record.length);
        sampleEnd = std::max(sampleEnd, start + record.length);
    }

    const std::uint16_t instrTableAram = cart.driver.probe.instrTableAram;
    // THE SFX-PATH STATE, transcribed into the terms the decoder reads (see the file header).
    // $34 = $FF is the driver's own SFX-mode flag; $39/$5F are the two percussion bases, 0 in this
    // state; $11FF is the BGM program base and must be 0 so the melodic program maps as the SFX
    // branch does (byte + 0).
    aram[0x34] = 0xff;
    aram[0x39] = 0x00;
    aram[0x5f] = 0x00;
    if (cart.profile == NinSpcProfile::QuintetActR) {
        aram[0x11ff] = 0x00;
    } else if (cart.driver.probe.programLookupAram != 0) {
        // ActRaiser 2's SFX branch BYPASSES the $0FE0 lookup; the decoder always applies it, so an
        // identity region is written where the lookup lives. It stops at the DIR page so the
        // sample directory is untouched; programs 0..0x1F map to themselves, covering the 0..11
        // the effects name (measured: no effect program exceeds 11 in either game).
        const std::size_t lookup = cart.driver.probe.programLookupAram;
        const std::size_t lookupEnd = std::min<std::size_t>(cart.dirPage, kAramSize);
        for (std::size_t p = 0; p < 0x20 && lookup + p < lookupEnd; ++p) {
            aram[lookup + p] = static_cast<std::uint8_t>(p);
        }
    }

    // THE SYNTHETIC SONG: [sectionPtr][$0000] playlist; the section's track 0 is the effect's own
    // ARAM address (the whole bank is in place, so the stream's own addresses stay valid).
    std::vector<Interval> occupied;
    addInterval(&occupied, 0, kStackPageEnd);
    addInterval(&occupied, cart.driver.block.dest,
                static_cast<std::size_t>(cart.driver.block.dest) + cart.driver.block.length);
    addInterval(&occupied, instrTableAram, instrTableAram + cart.instrumentBlock.length);
    addInterval(&occupied, cart.dirPage, static_cast<std::size_t>(cart.dirPage) + dirBlock.length);
    addInterval(&occupied, cart.bank.block.dest,
                static_cast<std::size_t>(cart.bank.block.dest) + cart.bank.block.length);
    addInterval(&occupied, samples.front().start, sampleEnd);
    if (cart.driver.probe.programLookupAram != 0) {
        addInterval(&occupied, cart.driver.probe.programLookupAram, cart.dirPage);
    }
    std::size_t playlistAram = 0;
    std::size_t sectionAram = 0;
    if (!chooseSongHome(occupied, entry.addr, &playlistAram, &sectionAram)) {
        result.error = {base::Code::CorruptHeader,
                        "no free ARAM gap below the effect streams was found for the synthetic "
                        "song"};
        return result;
    }
    aram[playlistAram] = static_cast<std::uint8_t>(sectionAram & 0xff);
    aram[playlistAram + 1] = static_cast<std::uint8_t>(sectionAram >> 8);
    aram[playlistAram + 2] = 0x00;
    aram[playlistAram + 3] = 0x00;
    aram[sectionAram] = static_cast<std::uint8_t>(entry.addr & 0xff);
    aram[sectionAram + 1] = static_cast<std::uint8_t>(entry.addr >> 8);
    for (std::size_t t = 1; t < 8; ++t) {
        aram[sectionAram + t * 2] = 0x00;
        aram[sectionAram + t * 2 + 1] = 0x00;
    }
    const std::uint8_t cursorZp = cart.driver.probe.cursorZp;
    if (cursorZp < kZeroPageEnd - 1) {
        aram[cursorZp] = static_cast<std::uint8_t>(playlistAram & 0xff);
        aram[cursorZp + 1] = static_cast<std::uint8_t>(playlistAram >> 8);
    }

    // THE DSP REGISTERS: the DIR page the driver selects is the one register the sample bank
    // depends on; the capture-measured MVOL is kept so the snapshot reads like the fixtures. The
    // echo write bit stays clear (our synthetic song carries no echo state of its own).
    dsp[0x5d] = static_cast<std::uint8_t>(cart.dirPage >> 8);
    dsp[0x0c] = cart.profile == NinSpcProfile::QuintetActR ? 0x60 : 0x47;  // docs/132 §2.6a

    // ACCEPTANCE inside the builder: the ordinary reader must decode THIS image and hear the same
    // number of notes the stream walk found. A build the ordinary path cannot read is refused
    // here rather than listed to the user.
    const base::Result<NinSpcSong> decoded = decodeNinSpcSpc(spc);
    if (!decoded.ok()) {
        result.error = {decoded.error.code,
                        "the synthetic ActRaiser sound-effect snapshot does not decode: " +
                            decoded.error.detail};
        return result;
    }
    if (decoded.value.sequence.noteCount != entry.notes) {
        result.error = {base::Code::CorruptHeader,
                        "the synthetic ActRaiser sound-effect snapshot decoded " +
                            std::to_string(decoded.value.sequence.noteCount) +
                            " notes where the cartridge's stream has " +
                            std::to_string(entry.notes)};
        return result;
    }
    result.value = std::move(spc);
    return result;
}

}  // namespace

std::vector<NinSpcActrRomSfx> listNinSpcActrRomSoundEffects(std::span<const std::uint8_t> rom,
                                                            NinSpcProfile profile) {
    std::vector<NinSpcActrRomSfx> rows;
    const base::Result<SfxCart> cart = probeCart(rom, profile);
    if (!cart.ok()) return rows;
    rows.reserve(cart.value.bank.entries.size());
    for (const SfxEntry& entry : cart.value.bank.entries) {
        NinSpcActrRomSfx row;
        row.index = entry.index;
        row.profile = profile;
        row.romOffset = cart.value.bank.block.payload + (entry.addr - cart.value.bank.block.dest);
        row.length = entry.length;
        row.addressIsAram = false;
        rows.push_back(row);
    }
    return rows;
}

base::Result<std::vector<std::uint8_t>> buildNinSpcActrRomSfxSpc(
    std::span<const std::uint8_t> rom, NinSpcProfile profile, int sfxIndex) {
    base::Result<std::vector<std::uint8_t>> result;
    const base::Result<SfxCart> cart = probeCart(rom, profile);
    if (!cart.ok()) {
        result.error = cart.error;
        return result;
    }
    const auto found = std::find_if(cart.value.bank.entries.begin(), cart.value.bank.entries.end(),
                                    [sfxIndex](const SfxEntry& entry) {
                                        return entry.index == sfxIndex;
                                    });
    if (found == cart.value.bank.entries.end()) {
        result.error = {base::Code::UnsupportedVersion,
                        "effect " + std::to_string(sfxIndex) +
                            " is not one of this cartridge's listed effects (the driver's table "
                            "indexes 1.." +
                            std::to_string(cart.value.bank.entries.empty()
                                               ? 0
                                               : cart.value.bank.entries.back().index) +
                            " are the populated entries)"};
        return result;
    }
    // DIR page candidates: try each in ROM order and keep the one whose sample bank derivation
    // completes (the stock boot block is the first valid one; a coincidental DIR-shaped block
    // cannot survive the chain + order-table proof).
    std::vector<Block> dirBlocks;
    if (!findDirBlocks(rom, cart.value.dirPage, &dirBlocks)) {
        result.error = {base::Code::UnsupportedVersion,
                        "the boot script's DSP DIR page was not found in the cartridge"};
        return result;
    }
    std::string why;
    for (const Block& dirBlock : dirBlocks) {
        std::vector<DirSample> samples;
        if (!dirPayloadLooksReal(rom.subspan(dirBlock.payload, dirBlock.length), &samples)) continue;
        SamplePlan plan;
        std::string planWhy;
        if (!deriveSamplePlan(rom, samples, &plan, &planWhy)) {
            if (why.empty()) why = planWhy;
            continue;
        }
        auto image = assembleSfxImage(rom, cart.value, dirBlock, samples, plan, *found);
        if (image.ok()) return image;
        if (why.empty()) why = image.error.detail;
    }
    result.error = {base::Code::UnsupportedVersion,
                    "the ActRaiser sample bank could not be rebuilt from the cartridge" +
                        (why.empty() ? std::string() : ": " + why)};
    return result;
}

}  // namespace akseq::codec::snes
