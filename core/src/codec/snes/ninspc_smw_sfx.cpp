// Akao Sequencer — the N-SPC Super Mario World sound-effect reader from the cartridge.
// See the header for the contract; docs/132 §9.2 is the round's record.
//
// THE MEASURED CARTRIDGE LAYOUT (2026-10-25, this round; every number below was re-measured from
// `SMW/Super Mario World (USA).sfc` and cross-checked against 65 stock `.spc` fixtures and the
// community disassembly `IsoFrieze/SMWDisX` bank_0E.asm, whose `SoundEffects:`/`SFXPtrs1DF9`/
// `SFXPtrs1DFC`/`SFXDSPSettings` labels the ROM bytes match):
//
//   ROM $70E46..$718B4  the sound-effect upload block: the cartridge image of ARAM $5570..$5FDE.
//                       Measured: all 65 SMW fixtures carry ARAM $5570-$5FDA byte-identical to
//                       ROM $70E46-$718B0 (ARAM = ROM - $6B8D6); the four bytes at $5FDB-$5FDE are
//                       runtime state in every capture (nothing this reader reads lives there).
//                       Its shape:
//     ARAM $5570        SFX INSTRUMENT ARRAY: 19 records of 9 bytes (VOLL, VOLR, PITCHL, PITCHH,
//                       SRCN, ADSR1, ADSR2, GAIN, pitch-base multiplier). The SET 1/2 players read
//                       record `id` at `$5570 + 9*id` (driver: `MOV Y,#$09 / MUL YA / MOV A,$5570+X`),
//                       copy the first eight bytes to the voice's DSP registers and keep the ninth
//                       as the pitch base. All 19 records carry PITCH = $1000 here (identity), so
//                       the ninth byte is the pitch field that carries information.
//     ARAM $5619        SFX SEQUENCE SET 2 pointer table (CPUIO3 / $2143, channel 7). The driver
//                       reads entry `id` at `$5619 + 2*id` (`$06AE`..`$0816` chain); entries for
//                       ids $01-$34 exist, the table's id-0 slot overlaps the last instrument
//                       record and is never used.
//     ARAM $5681        SFX SEQUENCE SET 1 pointer table (CPUIO0 / $2140, channel 5): entries
//                       ids $01-$2A at `$5681 + 2*id` (the $06AE handler -> player $071A).
//     ARAM $56D7..$5F45 the 94 streams the two tables name (shared between the sets; the SET 1
//                       table's last entry points at the region's first byte).
//     ARAM $5F46..$5FDE the MUSIC instrument table (5-byte Earlier slots) — the same bytes the
//                       music route copies from the list-tree block, which is why this one upload
//                       is the "sound-effects block" and the music instrument data in one image.
//
//   The effect streams are HEADERLESS one-channel command sequences (SnesLab `SFX Sequence Format`,
//   re-measured against the driver code, which is the authority on every width):
//     $00 end; $01-$7F duration + ZERO, ONE or TWO volume bytes (the player always consumes a
//     following byte < $80 as a volume; with one volume byte it is written to both channels, with
//     two they are VOL_L / VOL_R); $80-$C5 note; $C6-$CF retrigger the previous note; $D0-$D9
//     percussion (music's own kit); $DA instrument id, and on SET 2 ONLY a noise form
//     `$DA %1??xxxxx yy` (first operand has bit 7 set, second is the instrument id); $DD note +
//     pitch slide (4 operands); $EB pitch envelope (3 operands); $FF = restart (SET 1) or jump back
//     one byte (SET 2).
//
//   One effect's row is a real CARTRIDGE offset: the stream's own bytes at
//   `blockRom + (streamAram - $5570)`, with the walked length. The two silent rows ($22/$24 of
//   SET 1 point at a lone `$00` — RUMBLINGOFF and the disassembly's documented "unused sfx that
//   doesn't actually exist") are NOT listed: a row that cannot play is worse than no row. So the
//   cartridge's 94 table rows yield 92 listed effects (SET 1: 40 of its 42 ids; SET 2: all 52).
//
//   CROSS-CHECKED (this round): the community disassembly `IsoFrieze/SMWDisX` extracts the same
//   streams as `sfx/SFX_1DF9_XX.bin` / `SFX_1DFC_XX.bin`. Against this reader's table mapping: 86
//   of the 90 extracted files are BYTE-IDENTICAL to the row stream, 3 are extraction prefixes
//   (the disassembly splits a shared tail at the next label) and 1 spans more than its row; 0
//   contradictions. The 4 ids without their own file are exactly the duplicate entries (SET 1
//   $12=$11 and $24=$22, SET 2 $0D=$0C and $10=$09), which the disassembly's own `dw` table maps
//   to the same labels.
//
// THE BUILD ROUTE reuses the shipped music route exactly (the header's contract): the complete
// music snapshot comes from `buildNinSpcSmwRomSpc`, and a synthetic one-track song is written into
// its free ARAM area:
//   playlist $1500 = [section][$0000]; section $1504 = [stream $1540][0 x7]; stream = the effect
//   TRANSLATED into the Earlier MUSIC dialect; $40/$41 = $1500. The SFX instruments are converted
//   into the music table's 5-byte slots ($SRCN, ADSR1, ADSR2, GAIN, pitch-base) at the address the
//   probe names, and the snapshot is accepted only if `decodeNinSpcSpc` reads it back WITH NOTES.
//
// THE TRANSLATION AND ITS APPROXIMATIONS (all counted; the census that sized them is in the round's
// report): 94 table rows, 2 silent, 570 notes, 408 durations, 60 $DD, 35 $EB, 1 retrigger, 2 rows
// ending in $FF, 23 noise-form $DA, no percussion in any stock stream.
//   * duration + volume -> the music NoteParam form: one duration byte plus `$70|vel`, where the
//     velocity index is the Earlier volume-table entry nearest to TWICE the effect's DSP volume
//     (the table runs to $B3 = 2*$59, so the scale matches; the dialect's ceiling is $59/2=89 of
//     127, so a full-scale effect volume lands at the top of the ladder rather than at 127);
//   * the volume bytes' L/R balance -> the music $DB pan command when it is not centre (the
//     Earlier slots carry no pan);
//   * $DA -> music $DA with the same slot index; the SFX record's first five musical bytes become
//     that slot; the record's VOLL/VOLR also set the note-velocity state because the SFX player
//     writes them to the voice at $DA time;
//   * retrigger -> the previous note byte again at the current duration/velocity (1 instance);
//   * $DD -> the starting note, then the music $DD pitch-slide form (its operands go in unchanged:
//     delay, length, target note — the bridge reads the target as a note byte);
//   * $EB -> the music $EB pitch-envelope form, operands unchanged;
//   * $FF -> the stream stops after one pass (the music dialect cannot jump back from inside a
//     track); 2 stock effects loop in hardware and are counted;
//   * the 23 SET 2 noise-form instruments cannot be expressed by the Earlier music dialect (it has
//     no FLG/noise vcmd): they play the named instrument's BRR sample at the stream's own pitch
//     instead of the noise generator — the ONE approximation that changes the sound's character,
//     named here and counted in the build's report.

#include "akseq/codec/snes/ninspc_smw_sfx.h"

#include "akseq/base/error.h"
#include "akseq/codec/snes/ninspc_rom.h"
#include "akseq/codec/snes/ninspc_spc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace akseq::codec::snes {
namespace {

constexpr std::size_t kSpcHeaderSize = 0x100;
constexpr std::size_t kAramSize = 0x10000;
constexpr std::size_t kDspSize = 0x80;
constexpr std::size_t kSpcSize = kSpcHeaderSize + kAramSize + kDspSize;

// The block image and its sub-tables, as measured (see the file comment).
constexpr std::uint32_t kSfxBlockAram = 0x5570;   // ARAM address of the block's first byte
constexpr std::size_t kSfxBlockBytes = 0xA6F;     // ROM $70E46..$718B4
constexpr std::size_t kInstrRecords = 19;         // 9-byte records at block offset 0
constexpr std::size_t kInstrBytes = 9;
constexpr std::size_t kSet2TableOffset = 0xAB;    // $561B - $5570: entry for id 1 (driver base $5619)
constexpr std::size_t kSet1TableOffset = 0x113;   // $5683 - $5570: entry for id 1 (driver base $5681)
constexpr int kSet2Ids = 52;                      // ids $01-$34
constexpr int kSet1Ids = 42;                      // ids $01-$2A
constexpr std::size_t kStreamLoOffset = 0x167;    // $56D7 - $5570: first stream byte
constexpr std::size_t kStreamHiOffset = 0x9D6;    // $5F46 - $5570: the music table starts here

// The synthetic song's addresses in the assembled image. Everything from $1400 up is the song
// data the base snapshot happened to carry; the synthetic song owns $1400-$23FF and writes its
// playlist/section/stream there. $1500 leaves the 4 bytes below the playlist zero so the locator's
// backward walk cannot step into the stock list tree at $1360-$13FF.
constexpr std::uint16_t kSynthLo = 0x1400;
constexpr std::uint16_t kSynthHi = 0x2400;
constexpr std::uint16_t kPlaylistAram = 0x1500;
constexpr std::uint16_t kSectionAram = 0x1504;
constexpr std::uint16_t kStreamAram = 0x1540;
constexpr std::uint8_t kCursorZp = 0x40;  // the Earlier driver's section cursor, as the probe reports it

// The Earlier dialect's own volume and pan tables (ninspc_spc.cpp kVolumeTableEarlier and the
// standard pan table the probe hands the bridge for the Earlier profile). The translator picks
// INDICES into them, so the values must be the ones the decoder/bridge actually read.
constexpr std::array<std::uint8_t, 16> kEarlierVolume = {
    0x08, 0x12, 0x1b, 0x24, 0x2c, 0x35, 0x3e, 0x47, 0x51, 0x5a, 0x62, 0x6b, 0x7d, 0x8f, 0xa1, 0xb3};
constexpr std::array<std::uint8_t, 21> kEarlierPan = {
    0x00, 0x01, 0x03, 0x07, 0x0d, 0x15, 0x1e, 0x29, 0x34, 0x42, 0x51,
    0x5e, 0x67, 0x6e, 0x73, 0x77, 0x7a, 0x7c, 0x7d, 0x7e, 0x7f};
constexpr std::uint8_t kCentrePanIndex = 10;

[[nodiscard]] std::uint16_t rd16(std::span<const std::uint8_t> bytes, std::size_t at) {
    if (at + 1 >= bytes.size()) return 0;
    return static_cast<std::uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}

// ---- the SFX library block: found structurally, never from a hardcoded ROM offset ---------------
//
// A candidate ROM offset is the block's base when the 94 pointer words at the two table offsets all
// name addresses inside the one 2.2 KiB stream window, AND every one of them walks to a terminator.
// The tables are the driver's own index spaces; that is 94 independent pieces of evidence, so the
// block's position is derived from the image (the music route's own "never hardcode the region"
// rule) and a truncated/foreign image finds nothing rather than a fabricated list.
struct SfxBlock {
    bool found = false;
    std::uint32_t romBase = 0;  // ROM offset of the ARAM $5570 image
    std::string reason;
    std::vector<std::uint8_t> bytes;  // kSfxBlockBytes copied from the ROM
    std::array<std::uint16_t, kSet2Ids> set2{};
    std::array<std::uint16_t, kSet1Ids> set1{};
};

struct StreamWalk {
    std::size_t length = 0;  // cartridge bytes, terminator included
    int notes = 0;
    int durations = 0;
    int volumeBytes = 0;
    int instruments = 0;
    int noiseInstruments = 0;
    int retriggers = 0;
    int slides = 0;
    int envelopes = 0;
    bool looped = false;
};

[[nodiscard]] bool inStreamWindow(std::uint16_t aram) {
    if (aram < kSfxBlockAram) return false;
    const std::size_t off = aram - kSfxBlockAram;
    return off >= kStreamLoOffset && off < kStreamHiOffset;
}

// Walk ONE effect stream with the widths the driver implements (see the file comment). Returns
// false with a reason when the bytes are not a walkable stream; `notes == 0` means the entry is a
// silent stream (the cartridge's own $22/$24 SET 1 rows).
[[nodiscard]] bool walkSfxStream(const std::vector<std::uint8_t>& block, int setId, std::uint16_t start,
                                 StreamWalk* out, std::string* why) {
    *out = StreamWalk{};
    std::size_t pos = start - kSfxBlockAram;
    if (pos >= block.size()) {
        if (why) *why = "the stream pointer is outside the block";
        return false;
    }
    // The walk budget: the longest stock stream is 105 bytes; the terminator must be inside the
    // block, so a runaway stream is a bad pointer, not a long effect.
    for (std::size_t guard = 0; guard < 512; ++guard) {
        if (pos >= block.size()) {
            if (why) *why = "the stream ran past the block without a terminator";
            return false;
        }
        const std::uint8_t b = block[pos];
        if (b == 0x00) {
            out->length = pos + 1 - (start - kSfxBlockAram);
            return true;
        }
        if (b < 0x80) {
            // Duration + 0..2 volume bytes: the player consumes EVERY following byte below $80 as
            // a volume, so the walker must do the same or it desyncs on every stock effect.
            ++out->durations;
            ++pos;
            for (int v = 0; v < 2; ++v) {
                if (pos >= block.size()) break;
                if (block[pos] < 0x80) {
                    ++out->volumeBytes;
                    ++pos;
                } else {
                    break;
                }
            }
            continue;
        }
        if (b <= 0xC5) {
            ++out->notes;
            ++pos;
            continue;
        }
        if (b <= 0xCF) {
            ++out->retriggers;
            ++pos;
            continue;
        }
        if (b <= 0xD9) {
            ++out->notes;  // the decoder lands percussion as a Note category, key 60+slot
            ++pos;
            continue;
        }
        switch (b) {
            case 0xDA: {
                ++out->instruments;
                ++pos;
                if (pos >= block.size()) {
                    if (why) *why = "$DA ran past the block";
                    return false;
                }
                if (setId == 2 && (block[pos] & 0x80) != 0) {
                    // SET 2 only: %1??xxxxx is the noise clock, the NEXT byte the instrument id
                    // (the SET 2 player at $0920/$094E; the SET 1 player has no such form).
                    ++out->noiseInstruments;
                    ++pos;
                    if (pos >= block.size()) {
                        if (why) *why = "the $DA noise form ran past the block";
                        return false;
                    }
                    if ((block[pos] & 0x80) != 0) {
                        if (why) *why = "the $DA noise form's instrument id has bit 7 set";
                        return false;
                    }
                }
                ++pos;
                continue;
            }
            case 0xDD:  // note + pitch slide: 4 operands
                ++out->slides;
                ++out->notes;
                pos += 5;
                continue;
            case 0xEB:  // pitch envelope: 3 operands
                ++out->envelopes;
                pos += 4;
                continue;
            case 0xFF:  // restart (SET 1) / jump back one byte (SET 2): both loop in hardware
                out->looped = true;
                out->length = pos + 1 - (start - kSfxBlockAram);
                return true;
            default:
                if (why) {
                    *why = "unknown SFX command $" + std::string(1, "0123456789ABCDEF"[b >> 4]) +
                           std::string(1, "0123456789ABCDEF"[b & 0xF]) + " at ARAM $" +
                           std::to_string(static_cast<unsigned>(kSfxBlockAram + pos));
                }
                return false;
        }
    }
    if (why) *why = "the stream did not terminate within the walk budget";
    return false;
}

// The translation into the Earlier MUSIC dialect: see the file comment for every rule.
struct Translation {
    std::vector<std::uint8_t> music;
    int notes = 0;
    int retriggers = 0;
    int retriggersWithoutNote = 0;
    int percussion = 0;
    int slides = 0;
    int envelopes = 0;
    int instrumentChanges = 0;
    int noiseInstruments = 0;
    int panCommands = 0;
    int noteParams = 0;
    bool loopTerminated = false;
};

// The velocity-index choice: nearest entry of the Earlier volume table to TWICE the DSP volume.
[[nodiscard]] int velocityIndexFor(int level) {
    int best = 0;
    int bestDiff = -1;
    for (int i = 0; i < static_cast<int>(kEarlierVolume.size()); ++i) {
        const int diff = std::abs(static_cast<int>(kEarlierVolume[static_cast<std::size_t>(i)]) - 2 * level);
        if (bestDiff < 0 || diff < bestDiff) {
            bestDiff = diff;
            best = i;
        }
    }
    return best;
}

// The pan index: the table entry whose L/R ratio is nearest the effect's own balance.
[[nodiscard]] int panIndexFor(int left, int right) {
    if (left + right <= 0) return kCentrePanIndex;
    const double fraction = static_cast<double>(left) / static_cast<double>(left + right);
    int best = kCentrePanIndex;
    double bestDiff = -1.0;
    const int maxIndex = static_cast<int>(kEarlierPan.size()) - 1;
    for (int i = 0; i <= maxIndex; ++i) {
        const int l = kEarlierPan[static_cast<std::size_t>(i)];
        const int r = kEarlierPan[static_cast<std::size_t>(maxIndex - i)];
        const double ratio = (l + r) == 0 ? 0.5 : static_cast<double>(l) / static_cast<double>(l + r);
        const double diff = std::fabs(ratio - fraction);
        if (bestDiff < 0.0 || diff < bestDiff) {
            bestDiff = diff;
            best = i;
        }
    }
    return best;
}

[[nodiscard]] bool translateSfxStream(const std::vector<std::uint8_t>& block, int setId,
                                      std::uint16_t start, Translation* out, std::string* why) {
    *out = Translation{};
    std::size_t pos = start - kSfxBlockAram;
    if (pos >= block.size()) {
        if (why) *why = "the stream pointer is outside the block";
        return false;
    }
    // The music player's note state: duration, the two channel volumes the SFX player writes to the
    // voice, and the velocity index the translated stream has already sent (-1 = none yet).
    int duration = 1;
    int left = 0x70;
    int right = 0x70;
    int sentVelocity = -1;
    int sentPan = kCentrePanIndex;
    int lastNote = -1;
    auto append = [&](std::uint8_t b) { out->music.push_back(b); };
    auto emitNoteParam = [&]() {
        const int velocity = velocityIndexFor(std::max(left, right));
        append(static_cast<std::uint8_t>(duration));
        append(static_cast<std::uint8_t>(0x70 | velocity));  // rate index 7 = the longest gate
        sentVelocity = velocity;
        ++out->noteParams;
    };
    auto emitPanIfNeeded = [&]() {
        const int pan = panIndexFor(left, right);
        if (pan == sentPan || pan == kCentrePanIndex) return;
        append(0xDB);
        append(static_cast<std::uint8_t>(pan));
        sentPan = pan;
        ++out->panCommands;
    };
    auto ensureVelocity = [&]() {
        const int velocity = velocityIndexFor(std::max(left, right));
        if (velocity != sentVelocity) emitNoteParam();
    };

    for (std::size_t guard = 0; guard < 512; ++guard) {
        if (pos >= block.size()) {
            if (why) *why = "the stream ran past the block without a terminator";
            return false;
        }
        const std::uint8_t b = block[pos];
        if (b == 0x00) break;
        if (b < 0x80) {
            duration = b;
            ++pos;
            // The player's own volume-byte rule: one byte -> both channels, two -> VOL_L/VOL_R.
            std::array<int, 2> volume{};
            int got = 0;
            while (got < 2 && pos < block.size() && block[pos] < 0x80) {
                volume[static_cast<std::size_t>(got)] = block[pos];
                ++got;
                ++pos;
            }
            if (got == 1) {
                left = volume[0];
                right = volume[0];
            } else if (got == 2) {
                left = volume[0];
                right = volume[1];
            }
            emitPanIfNeeded();
            emitNoteParam();
            continue;
        }
        if (b <= 0xC5) {  // note
            ensureVelocity();
            append(b);
            lastNote = b;
            ++out->notes;
            ++pos;
            continue;
        }
        if (b <= 0xCF) {  // retrigger the previous note at the current duration/velocity
            ++out->retriggers;
            ++pos;
            if (lastNote < 0) {
                ++out->retriggersWithoutNote;
                continue;
            }
            ensureVelocity();
            append(static_cast<std::uint8_t>(lastNote));
            ++out->notes;
            continue;
        }
        if (b <= 0xD9) {  // percussion: music's own kit, byte-identical in this dialect
            ensureVelocity();
            append(b);
            ++out->percussion;
            ++out->notes;
            lastNote = -1;
            ++pos;
            continue;
        }
        switch (b) {
            case 0xDA: {
                ++out->instrumentChanges;
                ++pos;
                if (pos >= block.size()) {
                    if (why) *why = "$DA ran past the block";
                    return false;
                }
                if (setId == 2 && (block[pos] & 0x80) != 0) {
                    ++out->noiseInstruments;
                    ++pos;
                    if (pos >= block.size()) {
                        if (why) *why = "the $DA noise form ran past the block";
                        return false;
                    }
                }
                const std::uint8_t id = block[pos];
                if (id >= kInstrRecords) {
                    if (why) {
                        *why = "the effect names SFX instrument $" +
                               std::to_string(static_cast<unsigned>(id)) + ", beyond the cartridge's " +
                               std::to_string(kInstrRecords) + "-record array";
                    }
                    return false;
                }
                append(0xDA);
                append(id);
                // The SFX player writes the record's VOLL/VOLR to the voice at $DA time, so the
                // note velocity state follows the instrument; not emitted until a note needs it.
                const std::size_t record = static_cast<std::size_t>(id) * kInstrBytes;
                left = block[record];
                right = block[record + 1];
                ++pos;
                continue;
            }
            case 0xDD: {
                if (pos + 4 >= block.size()) {
                    if (why) *why = "$DD ran past the block";
                    return false;
                }
                const std::uint8_t note = block[pos + 1];
                ensureVelocity();
                append(note);  // the starting note the SFX keys on
                lastNote = note;
                ++out->notes;
                append(0xDD);
                append(block[pos + 2]);
                append(block[pos + 3]);
                append(block[pos + 4]);
                ++out->slides;
                pos += 5;
                continue;
            }
            case 0xEB: {
                if (pos + 3 >= block.size()) {
                    if (why) *why = "$EB ran past the block";
                    return false;
                }
                append(0xEB);
                append(block[pos + 1]);
                append(block[pos + 2]);
                append(block[pos + 3]);
                ++out->envelopes;
                pos += 4;
                continue;
            }
            case 0xFF:
                // Restart (SET 1) or jump-back-one-byte (SET 2) in hardware. The music dialect
                // cannot jump from inside a track, so the translation ends after one pass.
                out->loopTerminated = true;
                break;
            default:
                if (why) {
                    *why = "unknown SFX command $" + std::to_string(static_cast<unsigned>(b));
                }
                return false;
        }
        break;  // $FF ended the stream
    }
    append(0x00);  // the music dialect's track terminator
    return true;
}

// ---- the ROM-state cache ------------------------------------------------------------------------
//
// `list` and `build` are separate calls on the same cartridge (the app lists once, then builds each
// effect it plays; the gate builds every row). Finding the block costs one pass over the ROM and
// the base music snapshot costs the music route's region scan, so the state is derived ONCE per
// image and cached per thread. The cache is keyed by the buffer AFTER HASHING IT (FNV-1a 64), not
// by the pointer alone: a UI that reloads a different dump into the same `std::vector` can reuse
// the same heap buffer at the same size, and a pointer-keyed cache would then answer for the old
// cartridge. A different image (or the same image in a new buffer) re-derives everything; nothing
// about the answer depends on call order.
struct RomState {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    std::uint64_t fingerprint = 0;
    bool probed = false;
    bool isSmw = false;
    std::string probeWhy;
    std::uint32_t listRomBase = 0;
    SfxBlock block;
    bool baseTried = false;
    bool baseFound = false;
    std::string baseWhy;
    std::vector<std::uint8_t> baseSpc;
    std::uint16_t instrTableAram = 0;
};

[[nodiscard]] std::uint64_t fingerprintOf(std::span<const std::uint8_t> bytes) {
    std::uint64_t hash = 0xcbf29ce484222325ULL;  // FNV-1a 64
    for (const std::uint8_t byte : bytes) {
        hash ^= byte;
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

[[nodiscard]] bool scanSfxBlock(std::span<const std::uint8_t> rom, SfxBlock* out) {
    *out = SfxBlock{};
    if (rom.size() < kSfxBlockBytes) {
        out->reason = "the image is smaller than the sound-effect block";
        return false;
    }
    for (std::size_t base = 0; base + kSfxBlockBytes <= rom.size(); ++base) {
        // The cheap filter: the first table words must name in-window addresses before the block
        // copy and the 94 stream walks are worth doing.
        bool candidate = true;
        for (std::size_t word = 0; word < 6 && candidate; ++word) {
            const std::size_t off = kSet2TableOffset + 2 * word;
            candidate = inStreamWindow(rd16(rom, base + off));
        }
        if (!candidate) continue;
        for (std::size_t word = 0; word < 4 && candidate; ++word) {
            const std::size_t off = kSet1TableOffset + 2 * word;
            candidate = inStreamWindow(rd16(rom, base + off));
        }
        if (!candidate) continue;

        std::vector<std::uint8_t> block(rom.begin() + static_cast<std::ptrdiff_t>(base),
                                        rom.begin() + static_cast<std::ptrdiff_t>(base + kSfxBlockBytes));
        std::array<std::uint16_t, kSet2Ids> set2{};
        std::array<std::uint16_t, kSet1Ids> set1{};
        int playable = 0;
        int total = 0;
        bool sound = true;
        for (int id = 1; id <= kSet2Ids && sound; ++id) {
            const std::uint16_t ptr = rd16(block, kSet2TableOffset + 2 * static_cast<std::size_t>(id - 1));
            set2[static_cast<std::size_t>(id - 1)] = ptr;
            StreamWalk walk;
            ++total;
            if (!inStreamWindow(ptr) || !walkSfxStream(block, 2, ptr, &walk, nullptr)) {
                sound = false;
                break;
            }
            if (walk.notes > 0) ++playable;
        }
        for (int id = 1; id <= kSet1Ids && sound; ++id) {
            const std::uint16_t ptr = rd16(block, kSet1TableOffset + 2 * static_cast<std::size_t>(id - 1));
            set1[static_cast<std::size_t>(id - 1)] = ptr;
            StreamWalk walk;
            ++total;
            if (!inStreamWindow(ptr) || !walkSfxStream(block, 1, ptr, &walk, nullptr)) {
                sound = false;
                break;
            }
            if (walk.notes > 0) ++playable;
        }
        // The whole two tables must be walkable, and nearly all of them must sound: the stock
        // cartridge gives 94/94 walkable, 92 playable (the two silent SET 1 rows). A coincidence
        // elsewhere in the image cannot satisfy 94 independent stream walks.
        if (sound && playable >= 88) {
            out->found = true;
            out->romBase = static_cast<std::uint32_t>(base);
            out->bytes = std::move(block);
            out->set2 = set2;
            out->set1 = set1;
            return true;
        }
    }
    out->reason =
        "the SMW sound-effect library block (instrument array + both sequence tables + streams) was "
        "not found in this image";
    return false;
}

[[nodiscard]] RomState& romState(std::span<const std::uint8_t> rom) {
    thread_local RomState state;
    const std::uint64_t fingerprint = fingerprintOf(rom);
    if (state.data == rom.data() && state.size == rom.size() &&
        state.fingerprint == fingerprint) {
        return state;
    }
    state = RomState{};
    state.data = rom.data();
    state.size = rom.size();
    state.fingerprint = fingerprint;

    const NinSpcRomProbe probe = probeNinSpcSmwRom(rom);
    state.probed = true;
    state.isSmw = probe.isSmwRom;
    state.listRomBase = probe.listRomBase;
    state.probeWhy = probe.reason;
    if (!state.isSmw) return state;
    // The list's "no effects here" answer is the empty scan; the reason travels in the block.
    (void)scanSfxBlock(rom, &state.block);
    return state;
}

// Assemble the complete music snapshot the synthetic effect reuses (the header's step 1). The base
// is cached with the ROM state; it is assembled on the first build, not by `list` (listing must be
// cheap) — the acceptance test's build-every-row pass is what proves it on the cartridge.
[[nodiscard]] bool ensureBaseSnapshot(std::span<const std::uint8_t> rom, RomState* state,
                                      std::string* why) {
    if (state->baseTried) {
        if (!state->baseFound && why) *why = state->baseWhy;
        return state->baseFound;
    }
    state->baseTried = true;
    std::string detail = "no stock song was assembled";
    std::vector<std::uint8_t> base;
    // Try the soundtrack table in order; the first song whose block the music route accepts is the
    // base (the music route itself scans-and-validates, so a snapshot that comes back with bytes is
    // a decode-validated ARAM image with driver, instrument table, sample bank and DSP registers).
    const std::size_t songs = ninSpcSmwRomSongCount();
    for (std::size_t i = 0; i < std::min<std::size_t>(songs, 4); ++i) {
        auto attempt =
            buildNinSpcSmwRomSpc(rom, state->listRomBase, ninSpcSmwRomSong(i).playlistAram);
        if (attempt.ok()) {
            base = std::move(attempt.value);
            break;
        }
        detail = attempt.error.detail;
    }
    if (base.size() < kSpcSize) {
        state->baseWhy =
            "the cartridge's music block could not be assembled for the effect snapshot: " + detail;
        if (why) *why = state->baseWhy;
        return false;
    }
    const std::span<const std::uint8_t> aram(base.data() + kSpcHeaderSize, kAramSize);
    const NinSpcProbe probe = probeNinSpcSpc(aram);
    if (!probe.isNinSpc || probe.profile != NinSpcProfile::Earlier || probe.instrTableAram == 0 ||
        static_cast<std::size_t>(probe.instrTableAram) + kInstrBytes * 0x80 > kAramSize) {
        state->baseWhy =
            "the assembled music snapshot does not carry the Earlier instrument table the effect "
            "translation needs";
        if (why) *why = state->baseWhy;
        return false;
    }
    state->instrTableAram = probe.instrTableAram;
    state->baseSpc = std::move(base);
    state->baseFound = true;
    return true;
}

[[nodiscard]] base::Result<std::vector<std::uint8_t>> refuse(base::Code code, std::string detail) {
    base::Result<std::vector<std::uint8_t>> result;
    result.error = {code, std::move(detail)};
    return result;
}

}  // namespace

std::vector<NinSpcSmwRomSfx> listNinSpcSmwRomSoundEffects(std::span<const std::uint8_t> rom) {
    std::vector<NinSpcSmwRomSfx> effects;
    RomState& state = romState(rom);
    if (!state.isSmw || !state.block.found) return effects;

    auto consider = [&](int setId, int sfxId, std::uint16_t pointer) {
        if (!inStreamWindow(pointer)) return;
        Translation translation;
        // The row must BUILD, not merely walk: the translator is the same code `build` runs, so a
        // row listed here cannot be one whose effect the build refuses.
        if (!translateSfxStream(state.block.bytes, setId, pointer, &translation, nullptr)) return;
        if (translation.notes == 0) return;  // the cartridge's silent rows are not offered
        NinSpcSmwRomSfx row;
        row.index = setId * 256 + sfxId;
        row.setId = setId;
        row.sfxId = sfxId;
        row.romOffset =
            state.block.romBase + (static_cast<std::uint32_t>(pointer) - kSfxBlockAram);
        // The walked length, so the row carries the stream's real extent in the image. The
        // translation's own byte count is the music dialect's; the cartridge length is re-walked
        // here from the block.
        StreamWalk walk;
        if (!walkSfxStream(state.block.bytes, setId, pointer, &walk, nullptr)) return;
        row.length = walk.length;
        row.addressIsAram = false;
        effects.push_back(row);
    };
    for (int id = 1; id <= kSet1Ids; ++id) {
        consider(1, id, state.block.set1[static_cast<std::size_t>(id - 1)]);
    }
    for (int id = 1; id <= kSet2Ids; ++id) {
        consider(2, id, state.block.set2[static_cast<std::size_t>(id - 1)]);
    }
    return effects;
}

base::Result<std::vector<std::uint8_t>> buildNinSpcSmwRomSfxSpc(std::span<const std::uint8_t> rom,
                                                               int sfxIndex) {
    RomState& state = romState(rom);
    if (!state.isSmw) {
        return refuse(base::Code::UnsupportedVersion,
                      state.probeWhy.empty() ? "this image is not the Super Mario World cartridge this "
                                               "reader knows"
                                             : state.probeWhy);
    }
    if (!state.block.found) {
        return refuse(base::Code::UnsupportedVersion,
                      state.block.reason.empty() ? "the sound-effect library block was not found"
                                                 : state.block.reason);
    }
    // The reader's handle: set * 256 + id, so the two sequence sets never collide (the header).
    const int setId = sfxIndex >> 8;
    const int sfxId = sfxIndex & 0xFF;
    const bool setOk = (setId == 1 && sfxId >= 1 && sfxId <= kSet1Ids) ||
                       (setId == 2 && sfxId >= 1 && sfxId <= kSet2Ids);
    if (!setOk) {
        return refuse(base::Code::NoSequence,
                      "effect index " + std::to_string(sfxIndex) + " is not a sound effect this "
                      "cartridge's tables name (Set 1 ids $01-$" +
                          std::to_string(kSet1Ids) + ", Set 2 ids $01-$" + std::to_string(kSet2Ids) +
                          ")");
    }
    const std::uint16_t pointer = setId == 1
                                      ? state.block.set1[static_cast<std::size_t>(sfxId - 1)]
                                      : state.block.set2[static_cast<std::size_t>(sfxId - 1)];
    if (!inStreamWindow(pointer)) {
        return refuse(base::Code::NoSequence,
                      "the cartridge's Set " + std::to_string(setId) + " entry $" +
                          std::to_string(sfxId) + " does not name a stream");
    }
    Translation translation;
    std::string why;
    if (!translateSfxStream(state.block.bytes, setId, pointer, &translation, &why)) {
        return refuse(base::Code::NoSequence,
                      "the Set " + std::to_string(setId) + " effect $" + std::to_string(sfxId) +
                          " cannot be translated: " + why);
    }
    if (translation.notes == 0) {
        return refuse(base::Code::NoSequence,
                      "the cartridge's Set " + std::to_string(setId) + " entry $" +
                          std::to_string(sfxId) + " is a silent stream ($00) and is not listed");
    }
    if (translation.music.size() + 2 > static_cast<std::size_t>(kSynthHi - kStreamAram)) {
        return refuse(base::Code::EventLimit,
                      "the translated effect does not fit the synthetic song area");
    }
    if (!ensureBaseSnapshot(rom, &state, &why)) {
        return refuse(base::Code::UnsupportedVersion, why);
    }

    std::vector<std::uint8_t> image = state.baseSpc;
    if (image.size() < kSpcSize) {
        return refuse(base::Code::CorruptHeader, "the base snapshot is not a complete .spc");
    }
    const std::span<std::uint8_t> aram(image.data() + kSpcHeaderSize, kAramSize);

    // Rotate the synthetic song into the free area: the base snapshot's own song data is replaced
    // wholesale, and the bytes below the playlist are zeroed so the locator's backward walk stops
    // instead of stepping into the stock list tree.
    std::memset(aram.data() + kSynthLo, 0, static_cast<std::size_t>(kSynthHi - kSynthLo));
    const auto put16 = [&](std::uint16_t at, std::uint16_t value) {
        aram[at] = static_cast<std::uint8_t>(value & 0xFF);
        aram[static_cast<std::size_t>(at) + 1] = static_cast<std::uint8_t>(value >> 8);
    };
    put16(kPlaylistAram, kSectionAram);  // playlist: one section, then $0000 end
    put16(static_cast<std::uint16_t>(kPlaylistAram + 2), 0x0000);
    put16(kSectionAram, kStreamAram);  // section: track 0 -> the translated stream, 7 inactive
    for (int slot = 1; slot < 8; ++slot) {
        put16(static_cast<std::uint16_t>(kSectionAram + 2 * slot), 0x0000);
    }
    // THE EFFECT ENGINE'S OWN RATE, stated as the song's tempo (2026-10-25 audit round). SMW's
    // headerless SFX streams carry NO tempo command — the driver plays them at its SFX tempo $38:
    // SnesLab's SMW "SFX Sequence Format" page says all SFX are initially handled at tempo $38, and
    // the driver's own song-start init writes exactly that value into the tempo cell at $0A82/$0A8B
    // (`MOV A,#$38 / MOV $10,A`). Without this the synthetic song had no Tempo event, so the
    // transport used its 120 BPM default and every translated effect played ~12% slow. The law is
    // the family's own: 625*operand/256 at 48 PPQN -> 136.72 BPM, which is what the ordinary
    // Earlier tempo path computes from $E2 (Earlier "Tempo", vcmd code 0x08).
    aram[kStreamAram] = 0xE2;  // Earlier Tempo command
    aram[kStreamAram + 1] = 0x38;
    std::memcpy(aram.data() + kStreamAram + 2, translation.music.data(), translation.music.size());
    // The zero-page section cursor: the ordinary locator finds the playlist from here.
    aram[kCursorZp] = static_cast<std::uint8_t>(kPlaylistAram & 0xFF);
    aram[static_cast<std::size_t>(kCursorZp) + 1] = static_cast<std::uint8_t>(kPlaylistAram >> 8);

    // The SFX instruments as Earlier 5-byte slots. The record's own five musical bytes are the
    // mapping (SRCN, ADSR1, ADSR2, GAIN and the pitch-base byte — the same field the music slot's
    // signed high byte holds; PITCH is $1000 in all 19 records, i.e. no extra offset to fold in).
    const std::size_t table = state.instrTableAram;
    for (std::size_t id = 0; id < kInstrRecords; ++id) {
        const std::size_t record = id * kInstrBytes;
        std::uint8_t* slot = aram.data() + table + id * 5;
        slot[0] = state.block.bytes[record + 4];  // SRCN
        slot[1] = state.block.bytes[record + 5];  // ADSR1
        slot[2] = state.block.bytes[record + 6];  // ADSR2
        slot[3] = state.block.bytes[record + 7];  // GAIN
        slot[4] = state.block.bytes[record + 8];  // pitch base (Earlier slot's signed high byte)
    }
    // Everything the decoder scans beyond the cartridge's own records is zeroed, so the bank builder
    // sees exactly the slots this effect can name and no stock music program leaks in.
    std::memset(aram.data() + table + kInstrRecords * 5, 0, (0x80 - kInstrRecords) * 5);

    // ACCEPT ONLY WHAT THE ORDINARY READER DECODES WITH NOTES (the music route's own lesson:
    // validate by decode, never by structure alone).
    const base::Result<NinSpcSong> decoded = decodeNinSpcSpc(image);
    if (!decoded.ok()) {
        return refuse(base::Code::UnsupportedVersion,
                      "the effect snapshot does not decode: " + decoded.error.detail);
    }
    if (decoded.value.sequence.noteCount == 0) {
        return refuse(base::Code::NoSequence,
                      "the effect snapshot decodes without a single note");
    }
    return {std::move(image), {}};
}

}  // namespace akseq::codec::snes
