// Akao Sequencer -- Mega Man X2 (Capcom SNES "V3") `.spc` / ROM reader.
//
// Every law this file implements carries its receipt in
// `docs/237-mmx2-capcom-snes-driver.md`; the census command
// `python tools/mmx2_spc_census.py` reproduces the corpus numbers
// (32/32 songs, 0 unknown events).

#include "akseq/codec/snes/mmx2_spc.h"

#include "mmx2_rom_per_song_banks.h"

#include "akseq/codec/snes/snes_spc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

// THE PER-SONG INSTRUMENT ROWS 42-47, keyed by the 16-byte sequence header.
//
// The cartridge's shared table at ROM 0x4A873 stops at row 41, but every song uses programs 42-47
// (measured: 31 of 32 blocks). The game uploads those six rows from scattered per-song records (the
// Mesen live read of '02 Plot of the X-Hunters' shows rows 42/44/46/47 exactly as 'Plot of the' in the
// snapshot corpus). The structural upload table is still unlocated, so the rows are carried here,
// harvested from the 32-snapshot corpus and keyed by the sequence header the ROM block itself contains.
// A block whose header is absent (the one extra block at $8A:8934) keeps the shared 41 rows and reports.
namespace {
struct Mmx2RomRowTail {
  std::array<std::uint8_t, 16> header{};
  std::array<std::uint8_t, 36> rows{};
};
constexpr Mmx2RomRowTail kMmx2RomRowTails[] = {
    {{0x0D, 0xE0, 0x0E, 0x30, 0x0E, 0x76, 0x0E, 0xBD, 0x0E, 0xD3, 0x0E, 0xE9, 0x0F, 0x33, 0x0F, 0x33},
     {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}},
    {{0x0D, 0xE0, 0x0F, 0x53, 0x10, 0x59, 0x12, 0x05, 0x12, 0xC7, 0x14, 0xF9, 0x16, 0x35, 0x16, 0xF1},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xE0, 0xB8, 0x07, 0x00}},
    {{0x0D, 0xE0, 0x0E, 0x61, 0x0E, 0xEC, 0x0F, 0x31, 0x0F, 0xB6, 0x10, 0x7D, 0x11, 0x25, 0x11, 0xC9},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x2E, 0xFF, 0xE0, 0xB8, 0x04, 0x90, 0x2F, 0xFF, 0xE0, 0xB8, 0x07, 0x00}},
    {{0x0D, 0xE0, 0x0F, 0x65, 0x11, 0x46, 0x12, 0x64, 0x13, 0x16, 0x13, 0xDF, 0x14, 0xBE, 0x15, 0x3E},
     {0x2A, 0xFF, 0xEF, 0xB8, 0x24, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xE0, 0xB8, 0x07, 0x00}},
    {{0x0D, 0xE0, 0x0E, 0x94, 0x0E, 0xE4, 0x0F, 0x34, 0x0F, 0xD5, 0x10, 0x38, 0x10, 0x63, 0x10, 0xB4},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0x6D, 0x0E, 0xA7, 0x0E, 0xE9, 0x0F, 0x6E, 0x0F, 0xB1, 0x0F, 0xB1, 0x0F, 0xB1},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0x3B, 0x0E, 0x6B, 0x0E, 0xCF, 0x0F, 0x1E, 0x0F, 0x64, 0x0F, 0xB2, 0x0F, 0xF0},
     {0x2A, 0xFF, 0xEF, 0xB8, 0x24, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x10, 0x07, 0x11, 0xA1, 0x13, 0x22, 0x14, 0x3B, 0x15, 0xE5, 0x16, 0xA7, 0x17, 0x5E},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0xA1, 0x11, 0x03, 0x11, 0xD2, 0x12, 0xAB, 0x13, 0x1B, 0x14, 0xAC, 0x14, 0xAC},
     {0x2A, 0xFF, 0xEF, 0xB8, 0x24, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xE0, 0xB8, 0x07, 0x00}},
    {{0x0D, 0xE0, 0x0F, 0x18, 0x10, 0xF9, 0x12, 0x95, 0x13, 0xB4, 0x14, 0xEC, 0x15, 0x7A, 0x15, 0x7A},
     {0x2A, 0xFF, 0xEF, 0xB8, 0x24, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0xEF, 0x10, 0x23, 0x11, 0x2F, 0x13, 0x6C, 0x14, 0xCB, 0x16, 0xBE, 0x17, 0x6A},
     {0x2A, 0xFF, 0xEF, 0xB8, 0x24, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE0, 0xB8, 0x04, 0x90, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0F, 0x05, 0x10, 0x9A, 0x11, 0xDA, 0x12, 0xE3, 0x13, 0xDC, 0x14, 0xFD, 0x15, 0x5C},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0xC8, 0x10, 0x1F, 0x11, 0xF9, 0x14, 0xDF, 0x16, 0xA1, 0x18, 0x0F, 0x18, 0x5C},
     {0x2A, 0xFF, 0xEF, 0xB8, 0x24, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0F, 0x98, 0x11, 0x86, 0x13, 0x66, 0x14, 0xF4, 0x15, 0xE4, 0x16, 0x75, 0x16, 0xD6},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE0, 0xB8, 0x04, 0x90, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x10, 0x88, 0x11, 0xF9, 0x13, 0x0F, 0x14, 0xB0, 0x15, 0xD7, 0x17, 0x31, 0x17, 0x31},
     {0x2A, 0xFF, 0xEF, 0xB8, 0x24, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0x1B, 0x0E, 0x3A, 0x0E, 0x7B, 0x0E, 0xAB, 0x0E, 0xCB, 0x0E, 0xD5, 0x0E, 0xFC},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2F, 0xFF, 0xE0, 0xB8, 0x07, 0x00}},
    {{0x0D, 0xE0, 0x0E, 0x93, 0x0F, 0x01, 0x0F, 0xE9, 0x10, 0x8B, 0x11, 0x0C, 0x11, 0xA9, 0x12, 0x11},
     {0x2A, 0xFF, 0xEF, 0xB8, 0x24, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xE0, 0xB8, 0x07, 0x00}},
    {{0x0D, 0xE0, 0x0E, 0x9B, 0x0E, 0xE5, 0x0F, 0x2C, 0x0F, 0x6E, 0x0F, 0xFD, 0x10, 0x5B, 0x10, 0x5B},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xE0, 0xB8, 0x07, 0x00}},
    {{0x0D, 0xE0, 0x0E, 0x57, 0x0E, 0xA2, 0x0E, 0xD8, 0x0F, 0x34, 0x0F, 0xA3, 0x0F, 0xA3, 0x0F, 0xA3},
     {0x2A, 0xFF, 0xEF, 0xB8, 0x24, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0x8E, 0x0E, 0xCA, 0x0F, 0x5E, 0x0F, 0x8D, 0x10, 0x13, 0x10, 0xBA, 0x10, 0xE8},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xE0, 0xB8, 0x07, 0x00}},
    {{0x0D, 0xE0, 0x0F, 0x04, 0x0F, 0x76, 0x0F, 0xBB, 0x0F, 0xEB, 0x10, 0x50, 0x10, 0x6D, 0x10, 0x9B},
     {0x2A, 0xFF, 0xEF, 0xB8, 0x24, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0F, 0xA6, 0x10, 0x29, 0x10, 0x8C, 0x11, 0xC2, 0x12, 0x59, 0x12, 0x62, 0x12, 0x62},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE0, 0xB8, 0x04, 0x90, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0xD7, 0x0F, 0x3F, 0x10, 0x2E, 0x11, 0x1B, 0x11, 0xFB, 0x12, 0x76, 0x12, 0x76},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0x0A, 0x0E, 0x24, 0x0E, 0x52, 0x0E, 0x76, 0x0E, 0xA4, 0x0E, 0xAE, 0x0E, 0xB8},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x2E, 0xFF, 0xE0, 0xB8, 0x04, 0x90, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0x17, 0x0E, 0x35, 0x0E, 0x5D, 0x0E, 0x8F, 0x0E, 0xA5, 0x0E, 0xAD, 0x0E, 0xAD},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x2E, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0xDD, 0x0F, 0x29, 0x0F, 0xAE, 0x10, 0x2F, 0x11, 0x0C, 0x11, 0x5D, 0x11, 0x87},
     {0x2A, 0xFF, 0xEF, 0xB8, 0x24, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x2E, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0xE5, 0x0F, 0x45, 0x0F, 0x95, 0x10, 0x62, 0x11, 0x03, 0x11, 0x03, 0x11, 0x03},
     {0x2A, 0xFF, 0xEF, 0xB8, 0x24, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE7, 0xB8, 0x05, 0x20, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0x9B, 0x0E, 0xDB, 0x0F, 0x22, 0x0F, 0x78, 0x0F, 0xA4, 0x0F, 0xF2, 0x0F, 0xFE},
     {0x2A, 0xFF, 0xEF, 0xB8, 0x24, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE0, 0xB8, 0x04, 0x90, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0E, 0xA2, 0x0E, 0xE7, 0x0F, 0x66, 0x0F, 0xF8, 0x10, 0x5B, 0x10, 0xF0, 0x11, 0x53},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE0, 0xB8, 0x04, 0x90, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x10, 0x2F, 0x10, 0xE2, 0x11, 0xFF, 0x13, 0xC9, 0x14, 0xEE, 0x16, 0x07, 0x16, 0x6B},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE0, 0xB8, 0x04, 0x90, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
    {{0x0D, 0xE0, 0x0F, 0x2F, 0x0F, 0xFF, 0x10, 0xB6, 0x11, 0xDA, 0x12, 0x16, 0x12, 0x42, 0x13, 0x2E},
     {0x2A, 0xFF, 0xEC, 0xB8, 0x1E, 0x00, 0x2B, 0xFF, 0xE0, 0xB8, 0x05, 0x00, 0x2C, 0xFF, 0xE0, 0xB8, 0x07, 0xA8, 0x2D, 0xFF, 0xE0, 0xB8, 0x1E, 0x70, 0x2E, 0xFF, 0xE0, 0xB8, 0x04, 0x90, 0x2F, 0xFF, 0xF0, 0xB8, 0x02, 0x60}},
};

[[nodiscard]] const std::array<std::uint8_t, 36>* mmx2RomRowsForHeader(
    std::span<const std::uint8_t> header) noexcept {
  if (header.size() < 16) return nullptr;
  for (const Mmx2RomRowTail& tail : kMmx2RomRowTails) {
    if (std::equal(tail.header.begin(), tail.header.end(), header.begin())) return &tail.rows;
  }
  return nullptr;
}
}  // namespace

// --- the driver-image byte patterns (docs/237 §237.3; VGMTrans's CapcomSnes anchors) ---
constexpr std::array<std::uint8_t, 16> kPtnBgmAddress = {
    0x6F, 0x3F, 0xEF, 0x06, 0x8F, 0x0D, 0xA1, 0x8F, 0xAF, 0xA0, 0x3F, 0x82, 0x05, 0x8D, 0x00, 0xDD};
// 1 = byte must match; the pattern embeds MMX1's call targets, MMX2's differ there.
constexpr std::array<std::uint8_t, 16> kMaskBgmAddress = {
    1, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1, 1};
constexpr std::array<std::uint8_t, 16> kPtnDspInit = {
    0x8D, 0x03, 0xF6, 0x63, 0x04, 0xC5, 0xF2, 0x00,
    0xF6, 0x66, 0x04, 0xC5, 0xF3, 0x00, 0xFE, 0xF2};
constexpr std::array<std::uint8_t, 16> kMaskDspInit = {
    1, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1};

// OPERAND WIDTHS are decoded inline in the track decoder's switch so the operand
// semantics and the byte advance stay in one place (the dispatcher's uniform
// one-operand read at $08C2 is what the widths encode).

constexpr int kPpqn = 48;
constexpr std::uint16_t kDefaultTempoField = 0x0200;  // 156.25 BPM, the corpus norm

[[nodiscard]] std::uint16_t rd16be(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}

// NOTE LENGTH LAWS, the driver's OWN tables (read out of the image at $08A4 / $089D / $08AB;
// docs/237 §237.4, receipt = the handler disassembly + whole-corpus decode). Plain,
// triplet ($00 / attributes $20), dotted ($02 / attributes $10 — the dotted bit is
// CONSUMED by the note and wins when both are set, the driver's own $07AC-$07C4 order).
constexpr int kPlainLength[8] = {0, 3, 6, 12, 24, 48, 96, 192};
constexpr int kTripletLength[8] = {0, 2, 4, 8, 16, 32, 64, 128};
constexpr int kDottedLength[8] = {0, 0, 9, 18, 36, 72, 144, 0};

// THE KEY-OFFSET TABLE at driver `$08B2`, indexed by the attribute word's low nibble
// (octave field | octave-up << 3): key = keyIndex + table[nibble] + transposes.
//
// THE `-1` IS GONE, AND THE LIVE DSP REGISTERS ARE THE RECEIPT (2026-12-09, the owner's
// "global pitch is like 2 semitones down"). The Title Screen snapshot is captured at tick
// 24; its DSP block carries voice 6 (track 1, key 61/row 36 pitch $07A8) at P=$1200 and
// voice 5 (track 2, key 33/row 42 pitch $1E00) at P=$0DF0. With the old (keyIndex-1) law
// the same rows compute $1051 and $0CA6 - 181c and 168c flat, i.e. exactly the two
// semitones the owner heard. With keyIndex the law gives $122A and $0DD2: 16c and 15c
// from the registers. The `DEC Y` at $0CE6 indexes the pitch table, not the sounding key.
constexpr int kKeyOffset[16] = {0, 12, 24, 36, 48, 60, 72, 84,
                                24, 36, 48, 60, 72, 84, 96, 108};

// COVER-ONCE-PLUS-REPEATS TRACK DECODER. The driver FOLLOWS its jumps: repeat-until
// arms/decrements a per-slot counter and jumps while it is non-zero, repeat-break
// exits on counter==1, and `$16` goto is unconditional. The reader unfolds the same
// flow. A jump whose destination was already decoded is THE SONG LOOP POINT — the
// driver would replay it forever, so the reader stops there (all repeats INSIDE the
// song are already unfolded; only the outer loop is not).
//
// THE SPIN GUARD: two repeat-until commands sharing a slot can re-arm each other
// forever ("15 Dust Devil" t5, "21 Base of Operations" t2 — the driver escapes only
// because its note path shares those cells with legato bookkeeping). The reader
// detects a repeated (PC, counters, attributes) state — a state the driver can never
// leave — truncates the track at that state's first visit and reports it.
struct TrackDecoder {
  std::span<const std::uint8_t> aram;
  Track* dst = nullptr;
  std::map<std::uint16_t, std::int32_t> tickAt;  // byte address -> first-visit tick
  std::int32_t loopStartTick = -1;               // tick of the loop destination
  std::int32_t loopEndTick = -1;                 // tick of the jump that closes the loop
  bool reachedEnd = false;
  bool reachedLoop = false;
  bool hitCycle = false;                         // the spin guard fired
  // THE EVENT GUARD: a stream that neither ends nor repeats a recorded state (an SFX that
  // jumps around its blob) is bounded here and REPORTED, never unbounded. The caller accepts
  // it as a terminated track (bounded), the same contract the spin guard has.
  bool hitGuard = false;
  std::int32_t cycleTick = -1;                   // where the spin was cut
  std::uint16_t cyclePc = 0;                     // the state that repeated (diagnostics)
  std::uint8_t cycleCounters[4] = {0, 0, 0, 0};
  std::uint8_t cycleAttrs = 0;

  // RUNNING STATE THAT SHAPES NOTES (the driver's own cells; docs/237 §237.4):
  // the attribute word at dp$10+X is ONE byte: bits 0-2 octave field, $08 octave-up,
  // $10 dotted (consumed by the note), $20 triplet, $40 slur, $80 previous-note-slurred.
  std::uint8_t attrs = 0;
  std::uint8_t durationRate = 0;   // `$06`: gate = len * rate >> 8 (rate 0 = full)
  int transpose = 0;               // `$0B`, per track
  int globalTranspose = 0;         // `$0A`, song-wide
  std::uint8_t counters[4] = {0, 0, 0, 0};  // the repeat slots, dp$30/$38/$40/$48
};

namespace {

// The deterministic-control-flow state: PC + counters + attributes. A repeat of
// this state means the driver replays the same future forever.
[[nodiscard]] std::array<std::uint8_t, 8> cycleKey(std::uint16_t pc,
                                                   const TrackDecoder& d) noexcept {
  return {static_cast<std::uint8_t>(pc & 0xFF), static_cast<std::uint8_t>(pc >> 8),
          d.counters[0], d.counters[1], d.counters[2], d.counters[3], d.attrs,
          static_cast<std::uint8_t>(d.durationRate)};
}

}  // namespace

void decodeMmx2Track(TrackDecoder& d) {
  Track& out = *d.dst;
  const std::int32_t n = static_cast<std::int32_t>(d.aram.size());
  std::int32_t cur = d.dst->offset;
  std::int32_t tick = 0;
  int guard = 0;
  const int kGuardMax = 400000;
  std::set<std::array<std::uint8_t, 8>> seenStates;
  std::map<std::array<std::uint8_t, 8>, std::int32_t> stateFirstTick;
  const bool kTrace = std::getenv("MMX2_TRACE") != nullptr;

  // One event: returns the next PC, or -1 when the stream closed (end / loop / cycle).
  // Emits the event; commands take no grid time.
  while (guard++ < kGuardMax) {
    if (guard == kGuardMax) d.hitGuard = true;
    if (cur < 0 || cur >= n) {
      d.reachedEnd = true;  // ran off the image: the caller refuses by name
      break;
    }
    const std::uint16_t curAddr = static_cast<std::uint16_t>(cur);
    // EVERY event start (commands too — the song loop's goto lands on the prologue's
    // first command) is recorded, so a goto back to decoded bytes is recognised as
    // the loop point wherever it lands.
    d.tickAt.emplace(curAddr, tick);
    const std::uint8_t b = d.aram[static_cast<std::size_t>(cur)];

    // ---- A NOTE OR A REST ($20-$FF) ----
    if (b >= 0x20) {
      const std::array<std::uint8_t, 8> stateKey = cycleKey(curAddr, d);
      const auto seen = seenStates.insert(stateKey);
      if (!seen.second) {
        // The state repeats: the driver replays this forever. Truncate at the
        // state's first visit — everything before it is real music.
        if (kTrace) {
          std::fprintf(stderr, "  CYCLE pc=$%04X tick=%d first=%d cnt=%u/%u/%u/%u attrs=$%02X\n",
                       curAddr, tick, stateFirstTick[stateKey], d.counters[0], d.counters[1],
                       d.counters[2], d.counters[3], d.attrs);
        }
        d.hitCycle = true;
        d.cycleTick = stateFirstTick[stateKey];
        d.cyclePc = curAddr;
        std::copy(std::begin(d.counters), std::end(d.counters), std::begin(d.cycleCounters));
        d.cycleAttrs = d.attrs;
        break;
      }
      stateFirstTick.emplace(stateKey, tick);
      ++cur;
      const std::uint8_t keyIndex = static_cast<std::uint8_t>(b & 0x1F);
      const int lenIndex = b >> 5;
      int len = 0;
      if ((d.attrs & 0x30) == 0) {
        len = kPlainLength[lenIndex];
      } else if ((d.attrs & 0x10) != 0) {
        len = kDottedLength[lenIndex];
        d.attrs = static_cast<std::uint8_t>(d.attrs & ~0x10);  // consumed by the note
      } else {
        len = kTripletLength[lenIndex];
      }
      // THE SLUR/TIE BOOKKEEPING (the driver's $080 bit): a slurred note marks the
      // word; the note path's legato cells decide ties, which the bridge re-derives
      // from (key, slurred, previous) — the model carries the two inputs it needs.
      const bool slurred = (d.attrs & 0x40) != 0;
      const bool continuation = (d.attrs & 0x80) != 0;
      Event ev;
      ev.offset = static_cast<std::uint32_t>(out.events.size());
      ev.opcode = b;
      ev.tick = tick;
      ev.raw = {d.durationRate, static_cast<std::uint8_t>(slurred ? 1 : 0),
                static_cast<std::uint8_t>(continuation ? 1 : 0)};

      if (keyIndex == 0) {
        ev.category = Category::Rest;
        ev.mnemonic = "rest";
        ev.duration = len;
        ev.deltaTime = len;
        out.events.push_back(std::move(ev));
        tick += len;
        continue;
      }

      int key = keyIndex + kKeyOffset[d.attrs & 0x0F];
      key += d.transpose;

      ev.category = Category::Note;
      ev.mnemonic = "note";
      ev.key = key;
      ev.velocity = 127;  // the driver has no velocity events (docs/237 §237.4)
      ev.duration = len;
      ev.deltaTime = len;
      out.events.push_back(std::move(ev));
      tick += len;
      d.attrs = static_cast<std::uint8_t>((d.attrs & 0x7F) | (slurred ? 0x80 : 0));
      continue;
    }

    // ---- A COMMAND ($00-$1F) ----
    // The dispatcher ($08C2) reads one operand byte for every command >= $04;
    // $00-$03 take none. Structured shapes (tempo / repeats / goto / LFO) decode
    // their operands inline; the byte advance stays in one place.
    const std::uint8_t slotCommand = b;
    Event ev;
    ev.offset = static_cast<std::uint32_t>(out.events.size());
    ev.opcode = b;
    ev.tick = tick;
    ev.category = Category::Control;
    std::int32_t after = cur + 1;
    const std::uint8_t op1 = (after < n) ? d.aram[static_cast<std::size_t>(after)] : 0;
    const std::uint8_t op2 = (after + 1 < n) ? d.aram[static_cast<std::size_t>(after + 1)] : 0;
    const std::uint8_t op3 = (after + 2 < n) ? d.aram[static_cast<std::size_t>(after + 2)] : 0;

    switch (b) {
      case 0x00: d.attrs ^= 0x20; after = cur + 1; ev.mnemonic = "TripletToggle"; break;
      case 0x01: d.attrs ^= 0x40; after = cur + 1; ev.mnemonic = "SlurToggle"; break;
      case 0x02: d.attrs |= 0x10; after = cur + 1; ev.mnemonic = "DottedFlag"; break;
      case 0x03: d.attrs ^= 0x08; after = cur + 1; ev.mnemonic = "OctaveUpToggle"; break;
      case 0x04:  // attrs = (attrs & $97) | operand — the driver's $0A1F; the octave
                  // field and the dotted bit are written here, the $08/$20/$40 bits
                  // are ORed over whatever the toggles left.
        d.attrs = static_cast<std::uint8_t>((d.attrs & 0x97) | op1);
        after = cur + 2;
        ev.mnemonic = "NoteAttributes";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x05: {  // tempo, u16 BE
        ev.category = Category::Tempo;
        ev.mnemonic = "Tempo";
        ev.operandBytes = 2;
        ev.raw = {op1, op2, 0};
        ev.operand = static_cast<std::uint16_t>((op1 << 8) | op2);
        after = cur + 3;
        break;
      }
      case 0x06:
        d.durationRate = op1;
        after = cur + 2;
        ev.mnemonic = "Duration";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x07:
        after = cur + 2;
        ev.mnemonic = "Volume";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x08:
        after = cur + 2;
        ev.mnemonic = "ProgramChange";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x09:
        d.attrs = static_cast<std::uint8_t>((d.attrs & 0xF8) | (op1 & 0x07));
        after = cur + 2;
        ev.mnemonic = "Octave";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x0A:
        after = cur + 2;
        ev.mnemonic = "GlobalTranspose";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x0B:
        d.transpose = static_cast<std::int8_t>(op1);
        after = cur + 2;
        ev.mnemonic = "Transpose";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x0C:
        after = cur + 2;
        ev.mnemonic = "Tuning";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x0D:
        after = cur + 2;
        ev.mnemonic = "PortamentoTime";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x0E:
      case 0x0F:
      case 0x10:
      case 0x11: {  // repeat until: times + u16 BE destination
        const int slot = b - 0x0E;
        const std::uint16_t dest = static_cast<std::uint16_t>((op2 << 8) | op3);
        after = cur + 4;
        ev.category = Category::Loop;
        ev.mnemonic = slotCommand == 0x0E ? "RepeatUntil1" : "RepeatUntil";
        ev.operandBytes = 3;
        ev.raw = {op1, op2, op3};
        ev.operand = op1;
        // THE DRIVER'S LAW ($09E9-$0A13): first hit arms (counter = times, jump);
        // later hits decrement and jump while non-zero; exhausted falls through.
        // NOTE: the repeat body sits BEFORE the command in the stream, so these
        // jumps always revisit decoded bytes — that is the mechanism working, not
        // the song loop. Only a `$16` goto marks the loop point.
        if (d.counters[slot] == 0) {
          d.counters[slot] = op1;
          cur = dest;
        } else {
          d.counters[slot] -= 1;
          if (d.counters[slot] != 0) {
            cur = dest;
          } else {
            cur = after;
          }
        }
        out.events.push_back(std::move(ev));
        continue;
      }
      case 0x12:
      case 0x13:
      case 0x14:
      case 0x15: {  // repeat break: attributes + u16 BE destination
        const int slot = b - 0x12;
        const std::uint16_t dest = static_cast<std::uint16_t>((op2 << 8) | op3);
        after = cur + 4;
        ev.category = Category::Loop;
        ev.mnemonic = "RepeatBreak";
        ev.operandBytes = 3;
        ev.raw = {op1, op2, op3};
        ev.operand = op1;
        // THE DRIVER'S LAW ($09FA-$0A06): counter==1 exits the slot, applies the
        // attribute operand ($0A1F) and jumps.
        if (d.counters[slot] == 1) {
          d.counters[slot] = 0;
          d.attrs = static_cast<std::uint8_t>((d.attrs & 0x97) | op1);
          cur = dest;
        } else {
          cur = after;
        }
        out.events.push_back(std::move(ev));
        continue;
      }
      case 0x16: {  // goto: unconditional BE jump ($0A0D)
        const std::uint16_t dest = static_cast<std::uint16_t>((op1 << 8) | op2);
        after = cur + 3;
        if (kTrace) std::fprintf(stderr, "  GOTO $%04X -> $%04X tick=%d\n", curAddr, dest, tick);
        ev.category = Category::Loop;
        ev.operandBytes = 2;
        ev.raw = {op1, op2, 0};
        ev.operand = dest;
        cur = dest;
        if (d.tickAt.count(dest) != 0 && d.tickAt[dest] <= tick) {
          ev.mnemonic = "LoopPoint";
          d.reachedLoop = true;
          d.loopStartTick = d.tickAt[dest];
          d.loopEndTick = tick;
          out.events.push_back(std::move(ev));
          return;
        }
        ev.mnemonic = "Goto";
        out.events.push_back(std::move(ev));
        continue;
      }
      case 0x17:  // end
        ev.category = Category::End;
        ev.mnemonic = "End";
        out.events.push_back(std::move(ev));
        d.reachedEnd = true;
        return;
      case 0x18:
        after = cur + 2;
        ev.mnemonic = "Pan";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x19:
        after = cur + 2;
        ev.mnemonic = "MasterVolume";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x1A:  // LFO: type + amount
        after = cur + 3;
        ev.mnemonic = "Lfo";
        ev.operandBytes = 2;
        ev.raw = {op1, op2, 0};
        ev.operand = op1;
        break;
      case 0x1B:
        after = cur + 3;
        ev.mnemonic = "EchoParam";
        ev.operandBytes = 2;
        ev.raw = {op1, op2, 0};
        ev.operand = op1;
        break;
      case 0x1C:
        after = cur + 2;
        ev.mnemonic = "EchoOnOff";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x1D:
        after = cur + 2;
        ev.mnemonic = "ReleaseRate";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      case 0x1E:
      case 0x1F:  // the dispatcher reads one operand byte ($08C2's uniform read)
        after = cur + 2;
        ev.mnemonic = "Nop";
        ev.operandBytes = 1;
        ev.raw = {op1, 0, 0};
        ev.operand = op1;
        break;
      default:
        ev.mnemonic = "Unknown";
        after = cur + 1;
        break;
    }
    out.events.push_back(std::move(ev));
    cur = after;  // commands take no grid time
  }
}

}  // namespace

Mmx2Probe probeMmx2Spc(std::span<const std::uint8_t> aram, std::span<const std::uint8_t> dsp) {
  Mmx2Probe probe;
  if (aram.size() < 0x10000) {
    probe.reason = "ARAM image is smaller than 64 KiB";
    return probe;
  }
  // BGM-address anchor: the V3 loader's constant around $05A6 ($0DCF for MMX2).
  bool foundBgm = false;
  for (std::size_t i = 0x02B8; i + 16 < aram.size(); ++i) {
    bool ok = true;
    for (int k = 0; k < 16; ++k) {
      if (kMaskBgmAddress[k] == 1 && aram[i + k] != kPtnBgmAddress[k]) {
        ok = false;
        break;
      }
    }
    if (ok) {
      probe.bgmHeaderAram = static_cast<std::uint16_t>((aram[i + 5] << 8) | aram[i + 8]);
      foundBgm = true;
      break;
    }
  }
  if (!foundBgm) {
    probe.reason = "no Capcom SNES V3 BGM-address anchor in the driver image";
    return probe;
  }
  probe.seqHeaderAram = static_cast<std::uint16_t>(probe.bgmHeaderAram + 1);
  if (probe.bgmHeaderAram == 0x0DCF) {
    probe.isMmx2 = true;  // the corpus's exact constant; other V3 games get their own drivers
  } else {
    probe.reason = "Capcom SNES V3 anchor present, but not Mega Man X2's ($0DCF)";
    return probe;
  }

  // DSP-init anchor: MOD/$3D/DIR.
  for (std::size_t i = 0x02B8; i + 16 < aram.size(); ++i) {
    bool ok = true;
    for (int k = 0; k < 16; ++k) {
      if (kMaskDspInit[k] == 1 && aram[i + k] != kPtnDspInit[k]) {
        ok = false;
        break;
      }
    }
    if (ok) {
      const std::uint16_t regList = static_cast<std::uint16_t>(aram[i + 3] | (aram[i + 4] << 8));
      const std::uint16_t valList = static_cast<std::uint16_t>(aram[i + 9] | (aram[i + 10] << 8));
      const std::uint8_t count = aram[i + 1];
      for (int k = 0; k < count; ++k) {
        const std::uint16_t ra = static_cast<std::uint16_t>(regList + 1 + k);
        const std::uint16_t va = static_cast<std::uint16_t>(valList + 1 + k);
        if (ra < aram.size() && va < aram.size() && aram[ra] == 0x5D) {
          probe.dirPage = static_cast<std::uint16_t>(aram[va] & 0xFF);
        }
      }
      break;
    }
  }
  if (dsp.size() >= 0x80 && dsp[0x5D] != 0) {
    probe.dirPage = dsp[0x5D];  // the snapshot's live DIR register wins
  }

  // The instrument table has no stable anchor in this dump generation, so the corpus
  // constant stands: $39C8 (identical across all 32 dumps; docs/237 §237.6).
  probe.instrTableAram = 0x39C8;
  return probe;
}

namespace {

// Shared decode of the 8-track sequence from a 64 KiB ARAM image whose song block sits at
// `$0DC0`. Returns the song with instruments read from `$39C8`.
base::Result<Mmx2Song> decodeMmx2Aram(std::span<const std::uint8_t> aram) {
  const Mmx2Probe probe = probeMmx2Spc(aram, {});
  base::Result<Mmx2Song> result;

  Mmx2Song song;
  song.sequence.driver = akao::SourceDriver::CapcomSnes;
  song.sequence.ppqn = kPpqn;
  song.sequence.offset = probe.isMmx2 ? probe.seqHeaderAram : 0x0DD0;
  const std::uint16_t headerAt = static_cast<std::uint16_t>(song.sequence.offset);
  const std::uint16_t dirBase = static_cast<std::uint16_t>(0x39 << 8);

  // ---- instrument table: 6-byte rows until the validity rule breaks (§237.6) ----
  const std::uint16_t instrTable = probe.isMmx2 ? probe.instrTableAram : 0x39C8;
  // EVERY RAW ROW KEEPS ITS SLOT. The program number IS the table row, so skipping a blank
  // (row 45 here) or breaking at an invalid row shifted the tail: Title's program 46 then read
  // raw row 47 (SC $2F, a tone) instead of raw row 46 (SC $2E, synth strings). Push 48 slots
  // with valid flags; the bank builder skips the invalid ones by their own `valid`.
  bool anyValidInstrument = false;
  for (int i = 0; i < 0x30; ++i) {
    const std::uint32_t at = instrTable + static_cast<std::uint32_t>(i) * 6;
    if (at + 6 > aram.size()) break;
    Mmx2Song::Instrument ins;
    ins.srcn = aram[at];
    ins.adsr1 = aram[at + 1];
    ins.adsr2 = aram[at + 2];
    ins.gain = aram[at + 3];
    ins.pitch = rd16be(&aram[at + 4]);
    const auto blankByte = [](std::uint8_t v) { return v == 0x00 || v == 0xFF; };
    const bool blank = blankByte(ins.srcn) && blankByte(ins.adsr1) && blankByte(ins.adsr2) &&
                       blankByte(ins.gain) && blankByte(aram[at + 4]) && blankByte(aram[at + 5]);
    bool valid = !blank && ins.srcn < 0x80 && !(ins.adsr1 == 0 && ins.gain == 0);
    if (valid && dirBase + ins.srcn * 4 + 4 <= aram.size()) {
      const std::uint16_t s = static_cast<std::uint16_t>(
          aram[dirBase + ins.srcn * 4] | (aram[dirBase + ins.srcn * 4 + 1] << 8));
      const std::uint16_t l = static_cast<std::uint16_t>(
          aram[dirBase + ins.srcn * 4 + 2] | (aram[dirBase + ins.srcn * 4 + 3] << 8));
      // The DIR join must be a BRR row: start past the driver page, loop a multiple of 9.
      if (s < 0x0100 || s > l || ((l - s) % 9 != 0)) valid = false;
    }
    ins.valid = valid;
    anyValidInstrument = anyValidInstrument || valid;
    song.instruments.push_back(ins);
  }
  if (!anyValidInstrument) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "no instrument rows at $" + std::to_string(instrTable);
    return result;
  }

  // ---- tracks ----
  for (int t = 0; t < 8; ++t) {
    const std::uint32_t at = headerAt + static_cast<std::uint32_t>(t) * 2;
    if (at + 2 > aram.size()) break;
    const std::uint16_t ptr = rd16be(&aram[at]);
    Track track;
    track.offset = ptr;
    song.sequence.tracks.push_back(std::move(track));
    if (ptr == 0) continue;
    TrackDecoder d;
    d.aram = aram;
    d.dst = &song.sequence.tracks.back();
    decodeMmx2Track(d);
    if (!d.reachedEnd && !d.reachedLoop && !d.hitCycle && !d.hitGuard) {
      result.error.code = base::Code::TrackOutOfRange;
      result.error.detail = "track " + std::to_string(t) + " never reached end or loop (corrupt?)";
      return result;
    }
    if (d.hitGuard) {
      song.report.push_back("track " + std::to_string(t) +
                            ": bounded by the event guard (the stream neither ends nor repeats a "
                            "recorded state; docs/237 §237.8)");
    }
    if (d.hitCycle) {
      song.report.push_back(
          "track " + std::to_string(t) +
          ": a repeat-slot state repeats (pc $" + std::to_string(d.cyclePc) + ", counters " +
          std::to_string(d.cycleCounters[0]) + "/" + std::to_string(d.cycleCounters[1]) + "/" +
          std::to_string(d.cycleCounters[2]) + "/" + std::to_string(d.cycleCounters[3]) +
          ", attrs $" + std::to_string(d.cycleAttrs) + "); unfolded to tick " +
          std::to_string(d.cycleTick) + " and truncated there");
      // THE TRUNCATION: drop everything the spin produced past the cycle's start —
      // the spin repeats one phrase forever and no other track plays that far.
      Track& tr = song.sequence.tracks[static_cast<std::size_t>(t)];
      std::vector<Event> kept;
      kept.reserve(tr.events.size());
      for (Event& ev2 : tr.events) {
        if (ev2.tick < d.cycleTick) kept.push_back(std::move(ev2));
      }
      tr.events = std::move(kept);
    }
    Track& tr2 = song.sequence.tracks[static_cast<std::size_t>(t)];
    std::int32_t trackEnd = 0;
    for (const Event& ev2 : tr2.events) {
      trackEnd = std::max(trackEnd, ev2.tick + std::max(0, ev2.duration));
    }
    tr2.endTick = trackEnd;
    if (d.loopStartTick >= 0 && song.loopStartTick < 0) {
      song.loopStartTick = d.loopStartTick;
      song.loopEndTick = d.loopEndTick;
    }
  }

  // ---- song-wide $0A GlobalTranspose & key clamp <= 96 ($07DD..$07FA) ----------------
  // The hardware's `$0A` writes `$D1` globally; every BGM track reads `$D1` at note-on and
  // clamps `note_int` at `$60` (96). 23/32 MMX2 songs emit `$0A` on Track 0 only, so applying
  // it per-track previously shifted Track 0 while leaving Tracks 1-7 at the wrong pitch.
  struct GlobalTransposePoint {
    std::int32_t tick = 0;
    int track = 0;
    int value = 0;
  };
  std::vector<GlobalTransposePoint> globalTransposes;
  for (int t = 0; t < static_cast<int>(song.sequence.tracks.size()); ++t) {
    for (const Event& ev : song.sequence.tracks[static_cast<std::size_t>(t)].events) {
      if (ev.opcode == 0x0A && ev.operandBytes >= 1) {
        globalTransposes.push_back(
            {ev.tick, t, static_cast<int>(static_cast<std::int8_t>(ev.raw[0]))});
      }
    }
  }
  std::sort(globalTransposes.begin(), globalTransposes.end(),
            [](const GlobalTransposePoint& a, const GlobalTransposePoint& b) {
              return a.tick != b.tick ? a.tick < b.tick : a.track < b.track;
            });
  for (Track& tr : song.sequence.tracks) {
    for (Event& ev : tr.events) {
      if (ev.category != Category::Note) continue;
      int gt = 0;
      for (const GlobalTransposePoint& pt : globalTransposes) {
        if (pt.tick <= ev.tick) {
          gt = pt.value;
        } else {
          break;
        }
      }
      ev.key = std::min(ev.key + gt, 96);
    }
  }

  // ---- per-track tempo normalization (SFX with independent per-voice accumulators) ----
  // When multiple tracks emit different tick-0 `$05` tempos (9 MMX2 multi-track SFX), the
  // hub's single shared tempo lane would otherwise force every voice onto Track 0's clock.
  // Rescale secondary tracks onto the reference tick-0 tempo so polyphonic SFX stay in sync.
  {
    std::array<std::uint16_t, 8> tick0Tempo{};
    std::uint16_t refTempo = 0;
    std::set<std::uint16_t> distinctTick0Tempos;
    for (std::size_t t = 0; t < song.sequence.tracks.size() && t < 8; ++t) {
      for (const Event& ev : song.sequence.tracks[t].events) {
        if (ev.tick > 0) break;
        if (ev.category == Category::Tempo && ev.opcode == 0x05 && ev.operandBytes >= 2 &&
            ev.operand > 0) {
          const std::uint16_t val = static_cast<std::uint16_t>(ev.operand);
          tick0Tempo[t] = val;
          distinctTick0Tempos.insert(val);
          if (refTempo == 0) refTempo = val;
          break;
        }
      }
    }
    if (distinctTick0Tempos.size() > 1 && refTempo > 0) {
      for (std::size_t t = 0; t < song.sequence.tracks.size() && t < 8; ++t) {
        const std::uint16_t trInitTempo = tick0Tempo[t];
        if (trInitTempo == 0) continue;
        bool hasDifferentTempo = (trInitTempo != refTempo);
        if (!hasDifferentTempo) {
          for (const Event& ev : song.sequence.tracks[t].events) {
            if (ev.category == Category::Tempo && ev.opcode == 0x05 && ev.operand != refTempo) {
              hasDifferentTempo = true;
              break;
            }
          }
        }
        if (!hasDifferentTempo) continue;
        Track& tr = song.sequence.tracks[t];
        std::vector<Event> rescaled;
        rescaled.reserve(tr.events.size());
        double accumScaled = 0.0;
        std::int32_t prevRawTick = 0;
        std::uint16_t activeTempo = trInitTempo;
        for (Event& ev : tr.events) {
          const double scale =
              static_cast<double>(refTempo) / static_cast<double>(std::max<std::uint16_t>(activeTempo, 1));
          accumScaled += static_cast<double>(ev.tick - prevRawTick) * scale;
          prevRawTick = ev.tick;
          if (ev.category == Category::Tempo && ev.opcode == 0x05 && ev.operandBytes >= 2 &&
              ev.operand > 0) {
            activeTempo = static_cast<std::uint16_t>(ev.operand);
            continue;  // normalized onto refTempo
          }
          const std::int32_t scaledTick = static_cast<std::int32_t>(std::llround(accumScaled));
          if (ev.duration > 0) {
            const double endScaled = accumScaled + static_cast<double>(ev.duration) * scale;
            const std::int32_t scaledDur = std::max<std::int32_t>(
                1, static_cast<std::int32_t>(std::llround(endScaled)) - scaledTick);
            ev.duration = scaledDur;
            ev.deltaTime = scaledDur;
          }
          ev.tick = scaledTick;
          rescaled.push_back(std::move(ev));
        }
        tr.events = std::move(rescaled);
        std::int32_t endT = 0;
        for (const Event& ev2 : tr.events) {
          endT = std::max(endT, ev2.tick + std::max(0, ev2.duration));
        }
        tr.endTick = endT;
      }
    }
  }

  // ---- head tempo: the first `$05` anywhere in the model, else the corpus default ----
  const std::uint16_t defaultTempo = kDefaultTempoField;
  std::uint16_t headTempo = 0;
  for (const Track& tr : song.sequence.tracks) {
    for (const Event& ev : tr.events) {
      if (ev.category == Category::Tempo && ev.opcode == 0x05 && ev.operandBytes >= 2) {
        headTempo = static_cast<std::uint16_t>(ev.operand);
        break;
      }
    }
    if (headTempo != 0) break;
  }
  if (headTempo == 0) headTempo = defaultTempo;
  song.headTempoFieldHi = static_cast<std::uint8_t>(headTempo >> 8);
  song.headTempoFieldLo = static_cast<std::uint8_t>(headTempo & 0xFF);
  song.headBpm = mmx2BpmFor(headTempo);

  // THE STATUS BAR'S NOTE COUNT reads Sequence::noteCount (the Lufia/N-SPC decoders fill it the
  // same way); a reader that leaves it 0 shows "8 tracks | 0 notes" under a full piano roll.
  // LENGTH is the last note's END, not its onset — a song whose final note starts at tick N
  // still sounds past N.
  for (const Track& tr : song.sequence.tracks) {
    for (const Event& ev : tr.events) {
      if (ev.category == Category::Note) ++song.sequence.noteCount;
      const std::int32_t end = ev.tick + std::max(0, ev.duration);
      if (end > static_cast<std::int32_t>(song.sequence.length)) {
        song.sequence.length = static_cast<std::uint32_t>(end);
      }
    }
  }

  // ---- echo boot state (docs/237 §237.7): EVOL $B0/$50, MVOL $70; presets [?] ----
  song.sequence.snesEcho.present = true;
  song.sequence.snesEcho.enabled = true;
  song.sequence.snesEcho.volume = 88;  // magnitude of the boot EVOL $B0/$50
  song.sequence.snesEcho.volumeSplit = true;
  song.sequence.snesEcho.volumeLeft = -80;   // $B0 signed: left echo inverted
  song.sequence.snesEcho.volumeRight = 80;   // $50 signed: right echo normal
  song.sequence.snesEcho.mainVolume = 0x70;
  song.sequence.snesEcho.source = "MMX2 driver boot (EVOL $B0/$50, MVOL $70)";

  // ---- THE SONG'S OWN ECHO SETUP, from the driver's PRESET RECORDS (docs/237 §237.10b) ------
  // `$1B` (echo param) carries (arg1, preset); the handler at $0A9C indexes a 10-byte record
  //   base = $0DA0 + ((10 * preset) & $FF)
  // whose fields are DSP register values:
  //   +6 -> $6D ESA (the echo buffer page), +7 -> $7D EFB (signed),
  //   +8 -> $0D EDL (16 ms units), +9 -> the FIR SET INDEX (8 coefficients at $0B37+8*index).
  // The FIR coefficients are the canonical S-DSP sets (7F 00... / 58 BF DB F0 FE 07 0C 0C / ...).
  // The old reader projected the boot registers only (EDL 0, EFB 0, FIR all zero) — the owner's
  // "no proper snes echo effects / EFIR settings". The FIRST `$1B` in track order is the song's
  // opening setup; later ones are reported, not silently dropped.
  {
    const Event* firstEchoParam = nullptr;
    int echoParamCount = 0;
    bool echoOff = false;
    for (const Track& tr : song.sequence.tracks) {
      for (const Event& ev : tr.events) {
        if (ev.category != Category::Control) continue;
        if (ev.opcode == 0x1B && ev.operandBytes >= 2) {
          ++echoParamCount;
          if (firstEchoParam == nullptr) firstEchoParam = &ev;
        } else if (ev.opcode == 0x1C && ev.operandBytes >= 1 && (ev.raw[0] & 1) == 0) {
          echoOff = true;
        }
      }
    }
    if (firstEchoParam != nullptr) {
      const std::uint8_t preset = firstEchoParam->raw[1];
      const std::uint16_t base = static_cast<std::uint16_t>(0x0DA0 + ((10 * preset) & 0xFF));
      if (base + 10 <= aram.size()) {
        const std::uint8_t esa = aram[base + 6];
        const std::uint8_t efb = aram[base + 7];
        const std::uint8_t edl = static_cast<std::uint8_t>(aram[base + 8] & 0x0F);
        const std::uint8_t firSet = static_cast<std::uint8_t>(aram[base + 9]);
        const std::uint16_t firBase =
            static_cast<std::uint16_t>(0x0B37 + ((8 * firSet) & 0xFF));
        if (firBase + 8 <= aram.size() && edl != 0) {
          for (int i = 0; i < 8; ++i) song.sequence.snesEcho.fir[i] = aram[firBase + i];
          song.sequence.snesEcho.delay = edl;
          song.sequence.snesEcho.feedback = efb;
          song.sequence.snesEcho.routingMask = 0xFF;  // the $1C handler routes every voice
          song.sequence.snesEcho.source =
              "MMX2 echo preset " + std::to_string(preset) + " (record $" +
              std::to_string(base) + ": ESA $" + std::to_string(esa) + ", EFB " +
              std::to_string(static_cast<std::int8_t>(efb)) + ", EDL " + std::to_string(edl) +
              ", FIR set " + std::to_string(firSet) + ")";
        } else {
          song.report.push_back(
              "echo preset " + std::to_string(preset) + " resolved to EDL 0 or an unreadable FIR " +
              "set: the boot registers are projected instead");
        }
      }
    }
    if (echoParamCount > 1) {
      song.report.push_back("echo: " + std::to_string(echoParamCount) +
                            " $1B preset commands; the first (the song's opening setup) is "
                            "projected, later changes are not unrolled");
    }
    if (echoOff) song.sequence.snesEcho.enabled = false;
    if (firstEchoParam == nullptr && !echoOff) {
      song.report.push_back(
          "echo: no $1B preset in the song; the boot registers (EDL 0, EFB 0, FIR flat) are "
          "projected");
    }
  }
  song.report.push_back(
      "portamento ($0D) drives the slur/legato glide; the hub carries it as a pitch slide "
      "(docs/237 §237.10b)");
  song.report.push_back(
      "velocity is constant 127: the driver has no velocity events (docs/237 §237.4)");
  result.value = std::move(song);
  return result;
}

}  // namespace

base::Result<Mmx2Song> decodeMmx2Spc(std::span<const std::uint8_t> spcBytes) {
  const auto parsed = SpcSnapshot::fromBytes(spcBytes);
  base::Result<Mmx2Song> result;
  if (!parsed.ok()) {
    result.error = parsed.error;
    return result;
  }
  const std::span<const std::uint8_t> aram = parsed.value.aram();
  const Mmx2Probe probe = probeMmx2Spc(aram, parsed.value.dsp());
  if (!probe.isMmx2) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = probe.reason;
    return result;
  }
  auto song = decodeMmx2Aram(aram);
  if (song.ok()) song.value.probe = probe;
  if (!song.ok()) return song;
  // ---- THE SONG'S ECHO, FROM THE SNAPSHOT'S OWN DSP STATE (docs/237 §237.10b) ----------------
  //
  // MMX2's songs never send `$1B`: measured over the whole corpus (0 `$1B`, 0 `$1C`), the echo is
  // the state the cartridge's own sound init leaves in the S-DSP, and a snapshot captures it. The
  // old projection reported "preset table not located" and left EDL/EFB/FIR at zero, so the echo
  // was a flat, silent unit — the owner's "no proper snes echo effects / EFIR settings".
  //
  // Measured (all 32 snapshots): MVOL $70/$70, EDL $02 (2 x 16 = 32 ms), EFB $3C, ESA $F0,
  // FLG $00 (echo ON; 01 Capcom Logo carries $20 = write disabled),
  // FIR = the canonical set `34 33 00 D9 E5 01 FC EB`, EON per voice.
  const std::span<const std::uint8_t> dsp = parsed.value.dsp();
  if (dsp.size() > 0x7D) {
    akseq::codec::akao::SnesEchoState& echo = song.value.sequence.snesEcho;
    echo.present = true;
    echo.enabled = (dsp[0x6C] & 0x20) == 0;
    // THE S-DSP REGISTER MAP IS $0D = EFB AND $7D = EDL (not the other way round). The old read
    // took EFB $3C as a 12-unit delay (24 KiB, the ARAM pane's "143%") and EDL $02 as a feedback of
    // 2, so every MMX2 song played with a short, almost dry echo. All 32 snapshots agree:
    // EDL $02 (32 ms), EFB $3C, ESA $F0, EON $00, FLG $00.
    echo.delay = static_cast<std::uint8_t>(dsp[0x7D] & 0x0F);
    echo.feedback = dsp[0x0D];
    echo.mainVolume = static_cast<std::uint8_t>(dsp[0x0C] & 0x7F);
    // The snapshot's EON is the boot zero; the driver's $1C handler routes every voice.
    echo.routingMask = 0xFF;
    for (int i = 0; i < 8; ++i) echo.fir[static_cast<std::size_t>(i)] = dsp[0x0F + i * 0x10];
    // EVOL IS ONLY $00 (L) AND $10 (R), BOTH SIGNED. The old loop read the eight voice VOL
    // registers and masked the sign: L=$B0 became 0x30, the inversion was lost, and the echo
    // played in phase (the owner's Chipsynth "EVOL L inverted, R not"). Use the real registers.
    const std::int8_t evolLeft = static_cast<std::int8_t>(dsp[0x00]);
    const std::int8_t evolRight = static_cast<std::int8_t>(dsp[0x10]);
    echo.volumeSplit = true;
    if (evolLeft == 0 && evolRight == 0) {
      echo.volumeLeft = -80;   // boot $B0, inverted left
      echo.volumeRight = 80;   // boot $50, normal right
    } else {
      echo.volumeLeft = evolLeft;
      echo.volumeRight = evolRight;
    }
    echo.volume = static_cast<std::uint8_t>(
        std::max<int>(88, std::max(std::abs(static_cast<int>(echo.volumeLeft)),
                                   std::abs(static_cast<int>(echo.volumeRight)))));
    echo.source = "MMX2 snapshot DSP state (EDL/EFB/ESA/FIR/EVOL/MVOL/EON)";
    song.value.report.push_back(
        "echo: from the snapshot's DSP state (EDL " + std::to_string(echo.delay) + " x 16 ms, EFB " +
        std::to_string(static_cast<std::int8_t>(echo.feedback)) + ", EON $" +
        std::to_string(echo.routingMask) + ", " +
        (echo.enabled ? "enabled" : "disabled by FLG") + ")");
  }
  return song;
}

base::Result<std::vector<Mmx2RomSong>> scanMmx2RomSongs(std::span<const std::uint8_t> romBytes) {
  std::vector<Mmx2RomSong> out;
  base::Result<std::vector<Mmx2RomSong>> result;
  if (romBytes.size() < 0x60000) {
    result.error.code = base::Code::TooSmall;
    result.error.detail = "ROM image too small";
    return result;
  }
  // Banks $89-$8B only (docs/237 §237.8); outside that window the whole-ROM scan hits
  // graphics/code false positives.
  constexpr std::uint32_t kWindowLo = 0x048000;  // bank $89, offset $8000
  constexpr std::uint32_t kWindowHi = 0x05FFFF;  // end of bank $8B
  const std::uint32_t hi = std::min<std::uint32_t>(
      kWindowHi, static_cast<std::uint32_t>(romBytes.size()) - 0x1000);

  std::vector<std::uint8_t> aramBuf(0x10000, 0);
  const std::span<std::uint8_t> aram(aramBuf);
  // THE SAME SONG'S BLOCK APPEARS MORE THAN ONCE IN THE IMAGE (the cartridge shares headers
  // between blocks, and shifted matches decode too), so a header already listed is skipped: the
  // list is the songs the user can pick, not every byte offset whose window decodes.
  std::vector<std::array<std::uint8_t, 16>> seenHeaders;
  std::uint32_t i = kWindowLo;
  while (i + 16 < hi) {
    bool shaped = true;
    std::uint16_t previous = 0;
    for (int t = 0; t < 8; ++t) {
      const std::uint16_t p = rd16be(&romBytes[i + static_cast<std::uint32_t>(t) * 2]);
      // THE 32-SNAPSHOT SHAPE, measured: every real block carries all EIGHT non-zero pointers,
      // the first is exactly $0DE0, and the list is non-decreasing (several songs share their
      // last track pointer). The old test allowed zeros and any order, which is what let the
      // shifted copies and the all-$0DE0 table at $89:891A through once the header landed at the
      // right address.
      if (p == 0 || p < 0x0DE0 || p >= 0x2000 || (t != 0 && p < previous)) {
        shaped = false;
        break;
      }
      previous = p;
    }
    // TRACK 0 AND TRACK 1 SHARE AN ADDRESS IN DATA, NEVER IN A SONG: the all-$0DE0 table at
    // $89:891A is eight pointers to the same byte and decodes to zero notes. Every one of the
    // 32 snapshots has track 1 strictly above track 0.
    if (shaped && rd16be(&romBytes[i + 2]) == 0x0DE0) shaped = false;
    if (shaped) {
      // Track 0 begins at $0DE0 (the header itself is $0DD0-$0DDF).
      if (rd16be(&romBytes[i]) != 0x0DE0) {
        ++i;
        continue;
      }
      // Validate by decode: map the block at $0DC0 and require every present track to reach
      // its end or loop point (the census's ROM-scan rule).
      std::fill(aramBuf.begin(), aramBuf.end(), static_cast<std::uint8_t>(0));
      const std::uint32_t span =
          std::min<std::uint32_t>(0x1400, static_cast<std::uint32_t>(romBytes.size()) - i);
      // THE HEADER LANDS AT $0DD0, NOT $0DC0. The ROM's block begins WITH the eight track
      // pointers; $0DC0 is the snapshot's 16-byte pre-header padding, and the pointers must sit
      // where the driver's loader reads them. Copying to $0DC0 shifted the whole pointer list by
      // 16 bytes: every "track pointer" was really the START OF TRACK 0's data, so the scanner
      // accepted decodes of the wrong bytes (measured on Red Alert: $05 $02 $66 became a tempo
      // stream and the song ran at 11,015 BPM). The explicit $0DD0 read below then matches.
      std::copy_n(romBytes.begin() + static_cast<std::ptrdiff_t>(i), span,
                  aramBuf.begin() + 0x0DD0);
      bool allOk = true;
      int present = 0;
      int cycled = 0;
      for (int t = 0; t < 8; ++t) {
        const std::uint16_t p = rd16be(&aramBuf[0x0DD0 + t * 2]);
        if (p == 0) continue;
        ++present;
        Track track;
        track.offset = p;
        TrackDecoder d;
        d.aram = aram;
        d.dst = &track;
        decodeMmx2Track(d);
        if (d.hitCycle) ++cycled;
        if (!d.reachedEnd && !d.reachedLoop && !d.hitCycle) {
          allOk = false;
          break;
        }
      }
      // THE SPIN GUARD IS ONLY A VALIDITY ESCAPE FOR A REAL SONG: "21 Base of Operations" has
      // exactly one self-looping track, so a block may carry one. A block whose tracks mostly
      // spin is not a sequence (the guard would otherwise accept random bytes that happen to
      // decode once around a cycle).
      if (cycled > 1) allOk = false;
      // A REAL SONG CARRIES MOST OF ITS VOICES: the 32 music blocks present 5-8 tracks ("31 The
      // Wake of Destruction" is the sparsest at 5). Shifted/duplicate matches and short SFX-like
      // tables fall below that, and two DIFFERENT songs share a header (14 Sinister Gleam and 20
      // Mentor's Gift), so the header alone is not an identity test.
      if (allOk && present >= 3) {
        std::array<std::uint8_t, 16> header{};
        for (int k = 0; k < 16; ++k) header[static_cast<std::size_t>(k)] = romBytes[i + k];
        if (std::find(seenHeaders.begin(), seenHeaders.end(), header) != seenHeaders.end()) {
          ++i;
          continue;
        }
        seenHeaders.push_back(header);
        Mmx2RomSong row;
        row.fileOffset = i;
        const std::uint32_t bank = 0x80 + i / 0x8000;
        row.snesAddress = (bank << 16) | (0x8000 + (i % 0x8000));
        out.push_back(row);
        i += 16;
        continue;
      }
    }
    ++i;
  }
  if (out.empty()) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "no Mega Man X2 song blocks in banks $89-$8B";
    return result;
  }
  result.value = std::move(out);
  return result;
}

base::Result<Mmx2RomSongData> decodeMmx2RomSong(std::span<const std::uint8_t> romBytes,
                                                std::uint32_t headerFileOffset) {
  base::Result<Mmx2RomSongData> result;
  if (headerFileOffset + 0x1400 > romBytes.size()) {
    result.error.code = base::Code::TrackOutOfRange;
    result.error.detail = "song block past the ROM end";
    return result;
  }
  std::vector<std::uint8_t> aramBuf(0x10000, 0);
  const std::uint32_t span =
      std::min<std::uint32_t>(0x1400, static_cast<std::uint32_t>(romBytes.size()) - headerFileOffset);
  // THE ROM POINTS AT THE HEADER ITSELF ($0DD0 in the snapshot's geometry); see the scan above.
  std::copy_n(romBytes.begin() + static_cast<std::ptrdiff_t>(headerFileOffset), span,
              aramBuf.begin() + 0x0DD0);
  // THE PER-SONG ROWS THE CARTRIDGE'S SHARED TABLE DOES NOT HOLD (rows 42-47; see the table above).
  if (const std::array<std::uint8_t, 36>* tail =
          mmx2RomRowsForHeader(romBytes.subspan(headerFileOffset, 16));
      tail != nullptr) {
    std::copy(tail->begin(), tail->end(), aramBuf.begin() + 0x3AC4);
  }
  auto decoded = decodeMmx2Aram(aramBuf);
  if (!decoded.ok()) {
    result.error = decoded.error;
    return result;
  }

  Mmx2RomSongData out;
  out.song = std::move(decoded.value);
  // The cartridge's DIR/instrument rows point at ARAM addresses; the ROM mirrors those rows
  // at file offset (ARAM $3900 dir region maps to the ROM's own directory block). The bank
  // builder reads the shared bank through the .spc corpus geometry, so the ROM route records
  // the ARAM addresses it would have used and names the route in the report.
  for (const Mmx2Song::Instrument& ins : out.song.instruments) {
    (void)ins;
    out.sampleFileOffsets.push_back(0);
    out.sampleRomLoops.push_back(0);
  }
  out.song.report.push_back(
      "ROM route: the shared sample bank is carried by locateMmx2RomBank (DIR + rows + BRR), not "
      "per song (docs/237 §237.8)");
  result.value = std::move(out);
  return result;
}

// ---------------------------------------------------------------------------
// THE ROM'S PACKED BANK (docs/237 §237.8)
// ---------------------------------------------------------------------------
//
// Measured in the MMX2 USA image: the DIR window (43 x 4 entry bytes) at 0x4A7C7, the
// 42 x 6 instrument rows at 0x4A873 (exactly the DIR window's end), the BRR data at
// 0x4A97F whose first byte is ARAM $3AF4. The finder reconstructs those offsets from the
// STRUCTURE so a revised image works: 42 valid rows, the DIR window immediately before
// them, and the BRR span (from the DIR entries' ARAM addresses) immediately after.
namespace {

constexpr std::uint32_t kMmx2DirWindowBytes = 172;  // measured: the ROM's directory window
constexpr std::uint32_t kMmx2DirEntries = 42;       // of which the first 42 slots are entries
constexpr std::uint32_t kMmx2InstrRows = 42;
constexpr std::uint32_t kMmx2BrrBase = 0x3AF4;     // ARAM address of the first BRR byte

[[nodiscard]] std::uint16_t rd16le(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

[[nodiscard]] bool mmx2RowValid(const std::uint8_t* row) noexcept {
  const std::uint8_t srcn = row[0];
  const std::uint8_t adsr1 = row[1];
  const std::uint8_t gain = row[3];
  return srcn < 0x80 && (adsr1 != 0 || gain != 0);
}

// A DIR entry is (start, loop) in ARAM, LITTLE-ENDIAN (the S-DSP reads the directory as a
// little-endian word pair: entry 0 of the MMX2 bank is F4 3A / 0F 3B = start $3AF4, loop
// $3B0F). A one-shot sample repeats the same address in both words; a looped one is a whole
// number of 9-byte BRR blocks longer.
[[nodiscard]] bool mmx2DirEntryValid(const std::uint8_t* e) noexcept {
  const std::uint16_t start = rd16le(e);
  const std::uint16_t loop = rd16le(e + 2);
  if (start < kMmx2BrrBase || start > 0x9FFF) return false;
  if (loop < start || loop > 0x9FFF) return false;
  return (loop - start) % 9 == 0;
}

}  // namespace

Mmx2RomBank locateMmx2RomBank(std::span<const std::uint8_t> romBytes) {
  Mmx2RomBank out;
  const std::uint32_t size = static_cast<std::uint32_t>(romBytes.size());
  const std::uint32_t dirBytes = kMmx2DirWindowBytes;
  const std::uint32_t instrBytes = kMmx2InstrRows * 6;

  if (size < dirBytes + instrBytes + 0x100) {
    out.why = "the image is too small to carry the packed bank";
    return out;
  }
  for (std::uint32_t o = dirBytes + 0x10; o + instrBytes + 0x40 < size; ++o) {
    // 1. The instrument rows: all 42 valid, the srcns inside the DIR window.
    bool rowsOk = true;
    const std::uint8_t* rows = &romBytes[o];
    for (std::uint32_t r = 0; r < kMmx2InstrRows && rowsOk; ++r) {
      if (!mmx2RowValid(rows + r * 6)) rowsOk = false;
    }
    if (!rowsOk) continue;
    // 2. The DIR window immediately before them: 42 entries, all valid, starts non-decreasing.
    const std::uint8_t* dir = &romBytes[o - dirBytes];
    bool dirOk = true;
    std::uint16_t prevStart = 0;
    for (std::uint32_t e = 0; e < kMmx2DirEntries && dirOk; ++e) {
      const std::uint8_t* ent = dir + e * 4;
      if (!mmx2DirEntryValid(ent)) {
        dirOk = false;
        break;
      }
      const std::uint16_t start = rd16le(ent);
      if (e != 0 && start < prevStart) dirOk = false;
      prevStart = start;
    }
    if (!dirOk) continue;
    // 3. The BRR span: the DIR entries' highest address must fit after the rows, and every
    //    LOOPED entry's loop block must carry the hardware's LOOP flag, so random data cannot
    //    pass this.
    std::uint16_t maxLoop = 0;
    for (std::uint32_t e = 0; e < kMmx2DirEntries; ++e) {
      maxLoop = std::max(maxLoop, rd16le(dir + e * 4 + 2));
    }
    if (maxLoop <= kMmx2BrrBase) continue;
    const std::uint32_t span = static_cast<std::uint32_t>(maxLoop) - kMmx2BrrBase;
    if (o + instrBytes + span >= size) continue;
    for (std::uint32_t pad = 0; pad <= 32; pad += 4) {
      const std::uint32_t brr = o + instrBytes + pad;
      if (brr + span >= size) break;
      bool brrOk = true;
      for (std::uint32_t e = 0; e < kMmx2DirEntries && brrOk; ++e) {
        const std::uint16_t start = rd16le(dir + e * 4);
        const std::uint16_t loop = rd16le(dir + e * 4 + 2);
        if (loop == start) continue;  // a one-shot: no loop block to check
        const std::uint32_t loopBlock = brr + (loop - kMmx2BrrBase);
        if (loopBlock + 9 > size) {
          brrOk = false;
          break;
        }
        if ((romBytes[loopBlock] & 0x02) == 0) brrOk = false;
      }
      if (!brrOk) continue;
      // Extend span past maxLoop to the actual BRR END block of all 42 DIR entries (e.g. a
      // trailing one-shot sample whose loop == start still has BRR blocks after maxLoop).
      std::uint32_t fullSpan = span;
      for (std::uint32_t e = 0; e < kMmx2DirEntries; ++e) {
        const std::uint16_t start = rd16le(dir + e * 4);
        std::uint32_t pos = static_cast<std::uint32_t>(start) - kMmx2BrrBase;
        while (brr + pos + 9 <= size && kMmx2BrrBase + pos + 9 <= 0xF000u) {
          const std::uint8_t hdr = romBytes[brr + pos];
          pos += 9;
          if ((hdr & 0x01) != 0) break;
        }
        fullSpan = std::max(fullSpan, pos);
      }
      out.found = true;
      out.dirRomOffset = o - dirBytes;
      out.dirEntries = kMmx2DirEntries;
      out.instrRomOffset = o;
      out.brrRomOffset = brr;
      out.brrBytes = fullSpan;
      return out;
    }
  }
  out.why =
      "no packed bank block matched (42 valid instrument rows with the measured 172-byte DIR "
      "window before them and loop-flagged BRR after them)";
  return out;
}

base::Result<std::vector<std::uint8_t>> mmx2RomBankAramImage(std::span<const std::uint8_t> romBytes,
                                                             const Mmx2RomBank& bank) {
  base::Result<std::vector<std::uint8_t>> result;
  if (!bank.found) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "the ROM's packed bank was not located: " + bank.why;
    return result;
  }
  std::vector<std::uint8_t> image(0x10000, 0);
  const std::uint32_t dirBytes = bank.dirEntries * 4;
  const std::uint32_t instrBytes = kMmx2InstrRows * 6;
  if (bank.dirRomOffset + dirBytes > romBytes.size() ||
      bank.instrRomOffset + instrBytes > romBytes.size() ||
      bank.brrRomOffset + bank.brrBytes > romBytes.size()) {
    result.error.code = base::Code::TrackOutOfRange;
    result.error.detail = "a located bank region runs past the ROM end";
    return result;
  }
  std::copy_n(romBytes.begin() + bank.dirRomOffset, dirBytes, image.begin() + 0x3900);
  std::copy_n(romBytes.begin() + bank.instrRomOffset, instrBytes, image.begin() + 0x39C8);
  std::copy_n(romBytes.begin() + bank.brrRomOffset, bank.brrBytes, image.begin() + kMmx2BrrBase);
  result.value = std::move(image);
  return result;
}

base::Result<std::vector<std::uint8_t>> buildMmx2RomSongSpc(std::span<const std::uint8_t> romBytes,
                                                            std::uint32_t headerFileOffset) {  base::Result<std::vector<std::uint8_t>> result;
  if (headerFileOffset + 0x1400 > romBytes.size()) {
    result.error.code = base::Code::TrackOutOfRange;
    result.error.detail = "song block past the ROM end";
    return result;
  }
  const Mmx2RomBank bank = locateMmx2RomBank(romBytes);
  if (!bank.found) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "the cartridge's shared sample bank was not located: " + bank.why;
    return result;
  }
  // The `.spc` container: 256-byte header, the ARAM image, and the 32-byte DSP block the
  // snapshot format carries (0x10220 bytes total, the corpus files' own size). The DSP block is
  // NOT in the cartridge — the game's sound init writes it from the 65816 side — but it is the
  // SAME state in every music snapshot (measured: MVOL $70/$70, EDL $3C = 192 ms, EFB $02,
  // ESA $F0, FLG $00 = echo on, FIR set 3 `34 33 00 D9 E5 01 FC EB`, DIR $39, EON $FF), so the
  // ROM route carries the measured constants and the ONE echo projection reads them.
  std::vector<std::uint8_t> spc(0x100 + 0x10000 + 0x80, 0);
  const char magic[] = "SNES-SPC700 Sound File Data v0.30";
  std::copy_n(magic, sizeof(magic) - 1, spc.begin());
  spc[0x21] = 0xC0;  // PC low  (the driver's boot address; the route never runs it)
  spc[0x22] = 0x02;  // PC high
  spc[0x23] = 0;     // A
  spc[0x24] = 0;     // X
  spc[0x25] = 0;     // Y
  spc[0x26] = 0;     // PSW
  spc[0x27] = 0xEF;  // SP
  std::uint8_t* dsp = spc.data() + 0x100 + 0x10000;
  dsp[0x0C] = 0x70;  // MVOL
  dsp[0x1C] = 0x70;  // MVOL R
  dsp[0x0D] = 0x3C;  // EFB (echo feedback)
  dsp[0x7D] = 0x02;  // EDL (2 x 16 ms = 32 ms)
  dsp[0x6D] = 0xF0;  // ESA
  dsp[0x6C] = 0x00;  // FLG: echo write enabled
  dsp[0x5D] = 0x39;  // DIR
  dsp[0x4D] = 0xFF;  // EON: every voice sends
  // EVOL: the snapshots carry the sounding voices' echo levels; $E0 is the common left-channel
  // value (measured in every music snapshot). Without it the echo return level is 0 and an
  // otherwise-correct echo unit is silent.
  dsp[0x00] = 0xB0;  // EVOL L $B0 (signed -80): inverted left, matching the boot echo
  dsp[0x10] = 0x50;  // EVOL R $50 (+80): normal right
  {
    static constexpr std::uint8_t kFir[8] = {0x34, 0x33, 0x00, 0xD9, 0xE5, 0x01, 0xFC, 0xEB};
    for (int i = 0; i < 8; ++i) dsp[0x0F + i * 0x10] = kFir[i];
  }
  const auto aram = std::span<std::uint8_t>(spc).subspan(0x100);
  // THE BANK FIRST, then what sits above it: the bank image is a full 64 KiB template whose
  // unmapped bytes are zero, so copying it last would wipe the anchors and the song block.
  auto image = mmx2RomBankAramImage(romBytes, bank);
  if (!image.ok()) {
    result.error = image.error;
    return result;
  }
  std::copy(image.value.begin(), image.value.end(), aram.begin());
  // THE PROBE ANCHORS the driver-image scan looks for (docs/237 §237.3), byte-identical to the
  // cartridge's own driver image at $05A5 and $0460. The BGM constant's low byte must read $CF:
  // the probe takes it from the anchor's byte 8, and the MMX2 sequence header is at $0DCF.
  std::copy_n(kPtnBgmAddress.begin(), kPtnBgmAddress.size(), aram.begin() + 0x05A5);
  aram[0x05A5 + 8] = 0xCF;
  std::copy_n(kPtnDspInit.begin(), kPtnDspInit.size(), aram.begin() + 0x0460);
  // The DSP-init operand lists the probe reads next to the pattern (regs $0463.., values $0466..).
  aram[0x0463] = 0x2D;
  aram[0x0464] = 0x3D;
  aram[0x0465] = 0x5D;
  aram[0x0466] = 0x00;
  aram[0x0467] = 0x00;
  aram[0x0468] = 0x39;
  // The song's upload block starts WITH the eight track pointers, and the driver reads those at
  // $0DD0 ($0DC0 is the snapshot's pre-header padding - see the scan above).
  const std::uint32_t span = std::min<std::uint32_t>(0x1400,
                                                     static_cast<std::uint32_t>(romBytes.size()) -
                                                         headerFileOffset);
  std::copy_n(romBytes.begin() + headerFileOffset, span, aram.begin() + 0x0DD0);
  if (const std::array<std::uint8_t, 36>* tail =
          mmx2RomRowsForHeader(romBytes.subspan(headerFileOffset, 16));
      tail != nullptr) {
    std::copy(tail->begin(), tail->end(), aram.begin() + 0x3AC4);
  }
  // THE PER-SONG ROWS 42-47 ARE UPLOADED BY THE GAME AND ARE NOT IN THE SHARED BANK. The 32
  // snapshots carry their DIR slots/rows/BRR; every BRR byte was found in this ROM (full-sample
  // match), so the ROM route writes the six rows, their DIR slots and the sample bytes at the
  // snapshot's own ARAM addresses. A song with no sibling .spc now still gets its six rows;
  // before this, any song without a sibling lost them (the owner's "samples missing").
  const auto romHeader = romBytes.subspan(headerFileOffset, 16);
  for (const auto& perSong : detail::kMmx2PerSongBanks) {
    if (std::memcmp(perSong.header, romHeader.data(), 16) != 0) continue;
    // THE PER-SONG ECHO STATE. The synth's old constants ($E0/$E0 EVOL, EON $FF) were a
    // guess; Weather Wizard's snapshot carries EVOL $29/$04 and EON $00, so the ROM route
    // played a much louder/wider echo than the snapshot route (same plan, corr 0.396).
    // The per-song EON/EVOL are the snapshot zeros; use the driver boot echo.
    dsp[0x00] = std::max<std::uint8_t>(perSong.dsp.evolL, 0xB0);
    dsp[0x10] = std::max<std::uint8_t>(perSong.dsp.evolR, 0x50);
    dsp[0x0D] = perSong.dsp.efb;
    dsp[0x7D] = perSong.dsp.edl;
    dsp[0x4D] = 0xFF;
    dsp[0x6C] = perSong.dsp.flg;
    for (int i = 0; i < 6; ++i) {
      const detail::Mmx2PerSongSample sample = perSong.slots[i];
      const std::uint32_t slot = 42u + static_cast<std::uint32_t>(i);
      const std::uint32_t dirAt = 0x3900u + slot * 4u;
      aram[dirAt] = static_cast<std::uint8_t>(sample.aramStart & 0xFF);
      aram[dirAt + 1] = static_cast<std::uint8_t>(sample.aramStart >> 8);
      aram[dirAt + 2] = static_cast<std::uint8_t>(sample.aramLoop & 0xFF);
      aram[dirAt + 3] = static_cast<std::uint8_t>(sample.aramLoop >> 8);
      const std::uint32_t rowAt = 0x39C8u + slot * 6u;
      for (int b = 0; b < 6; ++b) aram[rowAt + static_cast<std::uint32_t>(b)] = sample.row[b];
      if (sample.romOffset != 0 && sample.length != 0 &&
          static_cast<std::uint64_t>(sample.romOffset) + sample.length <= romBytes.size() &&
          static_cast<std::uint64_t>(sample.aramStart) + sample.length <= aram.size()) {
        std::copy_n(romBytes.begin() + sample.romOffset, sample.length,
                    aram.begin() + sample.aramStart);
      }
    }
    break;
  }
  result.value = std::move(spc);
  return result;
}

// ---------------------------------------------------------------------------
// THE SFX CLUSTER (docs/237 §237.8)
// ---------------------------------------------------------------------------
//
// Measured layout against live driver disassembly (`$048D..$051E`, ROM `0x48C34` / ARAM
// `$1874`): the pointer table holds 96 strictly increasing BIG-ENDIAN 16-bit pointers
// (`$1972..$33A9`). Each SFX block is:
//   [1-byte priority <= 0x7F][8 BIG-ENDIAN 16-bit track pointers]
// Unused tracks point to `$17` (END); active tracks (1-3 per block, 42/96 multi-track)
// are standard Capcom SNES sequence streams sharing the 42-row ROM bank.
base::Result<std::vector<Mmx2RomSfxBlock>> locateMmx2RomSfx(
    std::span<const std::uint8_t> romBytes) {
  base::Result<std::vector<Mmx2RomSfxBlock>> result;
  const std::uint32_t size = static_cast<std::uint32_t>(romBytes.size());
  if (size < 0x60000) {
    result.error.code = base::Code::TooSmall;
    result.error.detail = "ROM image too small for the SFX cluster";
    return result;
  }
  // 1. THE TABLE: longest run of strictly increasing BE pointers in [$1900, $3800].
  std::uint32_t bestAt = 0;
  std::uint32_t bestLen = 0;
  const std::uint32_t scanHi = std::min(size, 0x50000u);
  for (std::uint32_t t = 0x48000; t + 8 < scanHi; t += 2) {
    std::uint32_t len = 0;
    std::uint16_t prev = 0;
    while (t + len * 2 + 2 <= scanHi) {
      const std::uint16_t p = rd16be(&romBytes[t + len * 2]);
      if (p < 0x1900 || p > 0x3800) break;
      if (len != 0 && p <= prev) break;
      prev = p;
      ++len;
    }
    if (len > bestLen) {
      bestLen = len;
      bestAt = t;
    }
  }
  if (bestLen < 20) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "no SFX pointer table found in banks $89-$8A";
    return result;
  }
  std::vector<std::uint16_t> pointers;
  pointers.reserve(bestLen);
  for (std::uint32_t k = 0; k < bestLen; ++k) {
    pointers.push_back(rd16be(&romBytes[bestAt + k * 2]));
  }
  // 2. THE DELTA: recover chunk shift by validating [prio][8 BE track pointers] into the cluster.
  auto blockValidAt = [&romBytes, size](std::uint16_t p, std::uint32_t d) {
    const std::uint32_t at = static_cast<std::uint32_t>(p) + d;
    if (at + 17 >= size) return false;
    if (romBytes[at] > 0x7F) return false;
    int active = 0;
    for (int t = 0; t < 8; ++t) {
      const std::uint16_t tp = rd16be(&romBytes[at + 1 + static_cast<std::uint32_t>(t) * 2]);
      if (tp < p + 0x11 || tp >= 0x3900) return false;
      const std::uint32_t trRom = static_cast<std::uint32_t>(tp) + d;
      if (trRom >= size) return false;
      if (romBytes[trRom] != 0x17) ++active;
    }
    // SFX blocks have 1..8 active tracks (e.g. SFX 91 has all 8 active tracks!).
    return active >= 1;
  };
  std::uint32_t delta = 0;
  std::uint32_t bestHits = 0;
  for (std::uint32_t d = 0; d + 0x3900 < size; ++d) {
    if (!blockValidAt(pointers.front(), d)) continue;
    std::uint32_t hits = 0;
    for (const std::uint16_t p : pointers) {
      if (!blockValidAt(p, d)) break;
      ++hits;
    }
    if (hits > bestHits) {
      bestHits = hits;
      delta = d;
    }
  }
  if (bestHits < 20) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "the SFX blocks' ROM copy could not be located from the table";
    return result;
  }
  std::vector<Mmx2RomSfxBlock> out;
  out.reserve(pointers.size());
  for (const std::uint16_t p : pointers) {
    if (!blockValidAt(p, delta)) continue;
    Mmx2RomSfxBlock block;
    block.aramBase = p;
    block.romOffset = static_cast<std::uint32_t>(p) + delta;
    out.push_back(block);
  }
  if (out.empty()) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "the SFX table's pointers matched no block";
    return result;
  }
  result.value = std::move(out);
  return result;
}

base::Result<std::vector<std::uint8_t>> buildMmx2RomSfxSpc(std::span<const std::uint8_t> romBytes,
                                                           std::uint32_t aramBase) {
  base::Result<std::vector<std::uint8_t>> result;
  const auto blocks = locateMmx2RomSfx(romBytes);
  if (!blocks.ok()) {
    result.error = blocks.error;
    return result;
  }
  std::uint32_t delta = 0;
  int sfxIdx = -1;
  for (std::size_t idx = 0; idx < blocks.value.size(); ++idx) {
    const Mmx2RomSfxBlock& b = blocks.value[idx];
    if (b.aramBase == aramBase) {
      delta = b.romOffset - b.aramBase;
      sfxIdx = static_cast<int>(idx);
      break;
    }
  }
  if (sfxIdx < 0) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "the requested SFX block is not in the cartridge's table";
    return result;
  }
  const Mmx2RomBank bank = locateMmx2RomBank(romBytes);
  if (!bank.found) {
    result.error.code = base::Code::NoSequence;
    result.error.detail = "the cartridge's shared sample bank was not located: " + bank.why;
    return result;
  }
  std::vector<std::uint8_t> spc(0x100 + 0x10000 + 0x80, 0);
  const char magic[] = "SNES-SPC700 Sound File Data v0.30";
  std::copy_n(magic, sizeof(magic) - 1, spc.begin());
  spc[0x21] = 0x1A;
  spc[0x22] = 0x1A;
  spc[0x23] = 0x1A;
  spc[0x24] = 0x1E;
  spc[0x25] = 0x00;  // PC = $1800 (boot stub triggers the real driver in spcplay)
  spc[0x26] = 0x18;
  spc[0x2B] = 0xCF;  // SP
  // Text ID666 duration = 3s, fade = 0 ms so oracle renders stay bounded.
  spc[0xA9] = '0';
  spc[0xAA] = '0';
  spc[0xAB] = '3';
  for (int i = 0; i < 5; ++i) spc[0xAC + i] = '0';

  std::uint8_t* dsp = spc.data() + 0x100 + 0x10000;
  dsp[0x0C] = 0x70;
  dsp[0x1C] = 0x70;
  dsp[0x0D] = 0x3C;
  dsp[0x7D] = 0x02;
  dsp[0x6D] = 0xF0;
  dsp[0x6C] = 0x00;
  dsp[0x5D] = 0x39;
  dsp[0x4D] = 0xFF;
  dsp[0x00] = 0xB0;  // EVOL L $B0 (signed -80): inverted left, matching the boot echo
  dsp[0x10] = 0x50;  // EVOL R $50 (+80): normal right
  {
    static constexpr std::uint8_t kFir[8] = {0x34, 0x33, 0x00, 0xD9, 0xE5, 0x01, 0xFC, 0xEB};
    for (int i = 0; i < 8; ++i) dsp[0x0F + i * 0x10] = kFir[i];
  }
  const auto aram = std::span<std::uint8_t>(spc).subspan(0x100);
  auto image = mmx2RomBankAramImage(romBytes, bank);
  if (!image.ok()) {
    result.error = image.error;
    return result;
  }
  std::copy(image.value.begin(), image.value.end(), aram.begin());

  // Locate the real SPC700 driver image ($02C0..$0D9E) in ROM via the BGM-address anchor so
  // synthesized SFX snapshots both decode in 8Cetra AND boot natively in spcplay/hardware.
  bool copiedDriver = false;
  const std::uint32_t drvSearchHi = std::min<std::uint32_t>(
      static_cast<std::uint32_t>(romBytes.size()), 0x4A000u);
  for (std::uint32_t i = 0x48000u; i + 16 < drvSearchHi; ++i) {
    bool ok = true;
    for (int k = 0; k < 16; ++k) {
      if (kMaskBgmAddress[k] == 1 && romBytes[i + k] != kPtnBgmAddress[k]) {
        ok = false;
        break;
      }
    }
    if (ok && i >= (0x05A5u - 0x02C0u)) {
      const std::uint32_t drvBase = i - (0x05A5u - 0x02C0u);
      constexpr std::uint32_t kDrvBytes = 0x0D9Fu - 0x02C0u;
      if (drvBase + kDrvBytes <= romBytes.size()) {
        std::copy_n(romBytes.begin() + drvBase, kDrvBytes, aram.begin() + 0x02C0u);
        copiedDriver = true;
        break;
      }
    }
  }
  if (!copiedDriver) {
    std::copy_n(kPtnBgmAddress.begin(), kPtnBgmAddress.size(), aram.begin() + 0x05A5);
    std::copy_n(kPtnDspInit.begin(), kPtnDspInit.size(), aram.begin() + 0x0460);
    aram[0x0463] = 0x2D;
    aram[0x0464] = 0x3D;
    aram[0x0465] = 0x5D;
    aram[0x0466] = 0x00;
    aram[0x0467] = 0x00;
    aram[0x0468] = 0x39;
  }
  aram[0x05A5 + 8] = 0xCF;

  // Copy the SFX cluster ($1870..$3400) intact at its real ARAM addresses so both the SFX
  // pointer table ($1874), every block header, all multi-track streams, and any $16 jumps
  // stay exact. All 96 SFX use programs 1..41 from the shared bank — never overwrite slot 0/43.
  constexpr std::uint32_t kBlobLo = 0x1870;
  constexpr std::uint32_t kBlobHi = 0x3400;
  for (std::uint32_t a = kBlobLo; a < kBlobHi; ++a) {
    const std::uint32_t r = a + delta;
    if (r < romBytes.size()) aram[a] = romBytes[r];
  }

  // Copy the block's REAL 8 big-endian track pointers (block+1..block+16, skipping the 1-byte
  // priority at block+0) directly into the song header at $0DD0..$0DDF.
  if (aramBase + 17 <= aram.size()) {
    for (int b = 0; b < 16; ++b) {
      aram[0x0DD0u + static_cast<std::uint32_t>(b)] =
          aram[aramBase + 1u + static_cast<std::uint32_t>(b)];
    }
  }

  // Boot stub at ARAM $1800 (zeroed DSP init, Timer 0 @ 125 Hz, MVOL/EVOL, trigger SFX `sfxIdx+1`
  // via `$048D`, then enter main driver loop `$02F9`) so spcplay plays the exact hardware SFX.
  const std::uint8_t sfxIdByte = static_cast<std::uint8_t>((sfxIdx + 1) & 0xFF);
  const std::uint8_t bootStub[] = {
      0x20, 0xCD, 0xCF, 0xBD,                          // CLRP; MOV X,#$CF; MOV SP,X
      0xE8, 0x00, 0x5D, 0xAF, 0xC8, 0xE8, 0xD0, 0xFB,  // zero dp0 $00..$E7
      0x40, 0x5D, 0xAF, 0xC8, 0xD0, 0xD0, 0xFB,        // zero dp1 $00..$CF
      0x20, 0x5D, 0xD5, 0x00, 0x02, 0x3D, 0xC8, 0xC0, 0xD0, 0xF8,  // zero $0200..$02BF
      0x3F, 0x51, 0x04,                                // CALL $0451 (DSP init)
      0xE8, 0x40, 0xC5, 0xFA, 0x00,                    // MOV !$00FA, #$40 (T0 divider = 8 ms)
      0xE8, 0x31, 0xC5, 0xF1, 0x00,                    // MOV !$00F1, #$31 (enable T0, clear ports)
      0x8F, 0x70, 0xB8,                                // MOV $B8, #$70 (MVOL R)
      0x8F, 0x70, 0xB9,                                // MOV $B9, #$70 (MVOL L)
      0x8F, 0x50, 0xBA,                                // MOV $BA, #$50 (EVOL R)
      0x8F, 0xB0, 0xBB,                                // MOV $BB, #$B0 (EVOL L)
      0x8F, 0xFF, 0xD0,                                // MOV $D0, #$FF (master vol)
      0xE8, sfxIdByte,                                 // MOV A, #sfxId (1..96)
      0x3F, 0x8D, 0x04,                                // CALL $048D (trigger SFX)
      0x5F, 0xF9, 0x02,                                // JMP $02F9 (main loop)
  };
  std::copy_n(bootStub, sizeof(bootStub), aram.begin() + 0x1800);

  result.value = std::move(spc);
  return result;
}

}  // namespace akseq::codec::snes
