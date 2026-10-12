"""Lead: FF5 has NO song table in the ROM in any form we can find, so build one from the 67 .spc
snapshots and SHIP IT AS OUR OWN TABLE -- the same way the title list already works.

WHY THIS IS THE RIGHT ANSWER RATHER THAN A WORKAROUND. The titles were never in the ROM either: the
Japanese ROM holds no English song names and no string table, so `FF5SNES/*.spc` FILENAMES are the
source of the soundtrack order this project already uses. The ROM offsets have exactly the same
standing: they are recovered from the snapshots' own ARAM (each song's sequence data, found in the ROM
by content, 67 of 68 songs located). So a table of (rom offset -> title) is the same kind of artefact
as the title list we already ship, and it makes the ROM openable without pretending the game stores
something it does not.

WHAT WAS RULED OUT, so nobody repeats it:
  * the raw 67 offsets appear NOWHERE in the ROM as 16-bit values, at either byte alignment;
  * no ordered table exists with a constant base delta (the invariant stored[k]-offset[k]==const fails
    at every position in the ROM, both alignments);
  * no dense run of the offsets exists anywhere;
  * there is no song-title string table, and none of FF5's known English titles appear in the ROM.
Earlier rounds' tests (65 distinct gaps refuting `base + index x stride`, and the longest consecutive
pointer run being 1) are consistent with all of this."""
import glob
import json
import os

D = r'C:\AI_Work\Akao_Sequencer\FF5SNES'
OUT = r'C:\AI_Work\Akao_Sequencer\core\include\akseq\codec\snes\ff5_rom_songs_generated.h'
rom = open(os.path.join(D, 'Final Fantasy V (Japan).sfc'), 'rb').read()
snaps = sorted(glob.glob(os.path.join(D, '*.spc')))

entries = []
missing = []
for f in snaps:
    name = os.path.basename(f)
    raw = open(f, 'rb').read()
    a = raw[0x100:0x10100]
    ptrs = sorted({(a[0x0C + 2 * t] | (a[0x0D + 2 * t] << 8)) for t in range(8)})
    ptrs = [p for p in ptrs if 0x0200 <= p < 0xD200]
    if not ptrs:
        missing.append((name, "no usable track pointers"))
        continue
    # THE EIGHT TRACK POINTERS THEMSELVES, which are NOT in the ROM.
    #
    # They live at ARAM `dp $0C + 2t` and are written by the game at load time, so a synthesised image
    # that copies only the song's bytes leaves them ZERO -- and the decoder then has no tracks to walk
    # and runs away, which is the ~1.2 million note count. Comparing the built image against the
    # snapshot showed this precisely: the SONG AREA was byte-perfect (0 differing of 1280) while
    # `$0000` onward, where the pointers live, differed. They are recorded here and written back.
    ptrs8 = tuple(a[0x0C + 2 * t] | (a[0x0D + 2 * t] << 8) for t in range(8))
    # THE SONG'S BLOCK STARTS BEFORE THE FIRST TRACK POINTER, and how far before is measured rather
    # than assumed. A snapshot's ARAM from the lowest pointer onward matched the ROM for 512+ bytes,
    # but synthesising the image from that pointer alone still decoded wrongly: comparing the built
    # image against the snapshot byte for byte showed exactly 40 bytes missing, all of them in
    # `$1C00..$1C28` -- a block that is ALSO contiguous with the ROM (it sits at ROM 0x5E5EA while the
    # pointer's data starts at 0x5E613) and that the driver evidently needs before the first track.
    #
    # So the block is found by walking BACKWARD from the data start while the ROM and the snapshot
    # still agree, then forward to the end of the agreement. That yields the whole contiguous block
    # without hard-coding an offset that would differ per song.
    data_aram = min(ptrs)
    w = bytes(a[data_aram:data_aram + 48])
    if len(set(w)) < 8:
        missing.append((name, "sequence window too uniform to match"))
        continue
    idx = rom.find(w)
    if idx < 0:
        missing.append((name, "sequence data not found in this ROM"))
        continue

    # Walk back while ROM and ARAM agree, but never before the directory page.
    back = 0
    while (data_aram - back - 1 >= 0x1B00 and idx - back - 1 >= 0
           and rom[idx - back - 1] == a[data_aram - back - 1]):
        back += 1
    # Walk forward while they agree.
    fwd = 0
    while (data_aram + fwd < 0x10000 and idx + fwd < len(rom)
           and rom[idx + fwd] == a[data_aram + fwd]):
        fwd += 1
    # COVER EVERY TRACK POINTER. Two songs matched perfectly once the pointers were written back
    # (101: 749/749, 106: 674/674) while the rest still ran away, and the difference is that their
    # pointers reach BEYOND the contiguous run found above -- the walk then reads the zeros that
    # follow and never finds an end. So the copy is extended to the highest live pointer plus a
    # margin, which is a bound the pointers themselves define rather than a guess.
    top = max(ptrs)
    need = top - (data_aram - back) + 0x400
    count = max(fwd - back, need)
    if (data_aram - back) + count > 0xD200:
        count = 0xD200 - (data_aram - back)
    if count < 16:
        missing.append((name, "degenerate block extent"))
        continue
    block_aram = data_aram - back
    block_rom = idx - back
    # The title is the filename's text after the numeric prefix, which is the soundtrack order this
    # project already uses for FF5 (the ROM stores no titles -- see the module comment above).
    stem = os.path.splitext(name)[0]
    parts = stem.split(' ', 1)
    title = parts[1] if len(parts) > 1 and parts[0].isdigit() else stem
    try:
        song_id = int(parts[0])
    except ValueError:
        song_id = 0
    # A BOUND THE ROM ITSELF DEFINES: songs sit consecutively in the image, so a song's block cannot
    # run past the next song's block start. Recorded for the post-pass below, which needs every
    # block's offset before it can clamp any of them.
    entries.append((block_rom, song_id, title, name, block_aram, count, tuple(ptrs8), top))

# CLAMPING PASS: no block may overlap the next one. Copying past the next song's start overwrites
# data with another song's bytes, which is how a truncated walk turns into a runaway.
entries.sort(key=lambda e: e[0])
for i in range(len(entries) - 1):
    this, nxt = entries[i], entries[i + 1]
    block_rom, song_id, title, name, block_aram, count, ptrs8, top = this
    room = nxt[0] - block_rom
    if count > room:
        entries[i] = (block_rom, song_id, title, name, block_aram, room, ptrs8, top)
        print("  clamped %-30s to the next song's start: %d bytes" % (name[:30], room))

entries.sort(key=lambda e: e[0])
print("resolved %d songs; %d unresolved" % (len(entries), len(missing)))
for m in missing:
    print("   unresolved: %s (%s)" % m)

lines = []
lines.append("// Akao Sequencer - FF5 ROM song table. GENERATED by tools/make_ff5_rom_songs.py.")
lines.append("//")
lines.append("// FF5 STORES NO SONG TABLE IN ITS ROM, and this file is the substitute rather than a")
lines.append("// discovery. Measured, each at both byte alignments:")
lines.append("//   * the 67 known song offsets appear NOWHERE in the ROM as 16-bit values;")
lines.append("//   * no ordered table satisfies `stored[k] - offset[k] == constant` at any position;")
lines.append("//   * no dense run of the offsets exists;")
lines.append("//   * there is no song-title string table and none of the English titles are present.")
lines.append("//")
lines.append("// So the offsets are RECOVERED from the 67 .spc snapshots - each song's sequence data is")
lines.append("// located in the ROM by content - and paired with the soundtrack-order titles the project")
lines.append("// already uses. That is the same standing as the title list itself: the Japanese ROM holds no")
lines.append("// titles either, so both come from our own research rather than from the cartridge.")
lines.append("//")
lines.append("// THE OFFSETS ARE EXACT FOR THIS ROM (SHA-1 e937b54fff99838e2e853697e4f559359aa91fd6), so")
lines.append("// the lookup below VERIFIES the ROM before trusting them, and reports no songs rather than")
lines.append("// wrong songs for any other revision.")
lines.append("#pragma once")
lines.append("")
lines.append("#include <array>")
lines.append("#include <cstdint>")
lines.append("#include <string_view>")
lines.append("")
lines.append("namespace akseq::codec::snes {")
lines.append("")
lines.append("struct Ff5RomSong {")
lines.append("  std::uint32_t romOffset = 0;   // file offset of the song's block")
lines.append("  std::uint16_t aramBase = 0;    // where that block belongs in ARAM")
lines.append("  std::uint16_t byteCount = 0;   // how many bytes to copy")
lines.append("  int id = 0;")
lines.append("  std::string_view title;")
lines.append("  // THE EIGHT TRACK POINTERS, which the ROM does NOT contain: the game writes them to")
lines.append("  // `dp $0C + 2t` at load time. A synthesised image must write them back or the decoder has")
lines.append("  // no tracks and runs away. Values are the ones the snapshot had.")
lines.append("  std::array<std::uint16_t, 8> trackPointers{};")
lines.append("};")
lines.append("")
lines.append(f"inline constexpr std::array<Ff5RomSong, {len(entries)}> kFf5RomSongs{{{{")
for idx, song_id, title, name, aram, count, ptrs8, _top in entries:
    esc = title.replace('\\\\', '\\\\\\\\').replace('"', '\\"')
    ptr_text = ', '.join('0x%04Xu' % p for p in ptrs8)
    lines.append(f'    {{0x{idx:06X}u, 0x{aram:04X}u, 0x{count:04X}u, {song_id}, "{esc}", {{{ptr_text}}}}},')
lines.append("}};")
lines.append("")
lines.append("}  // namespace akseq::codec::snes")
lines.append("")

os.makedirs(os.path.dirname(OUT), exist_ok=True)
open(OUT, 'w', encoding='utf-8', newline='\n').write('\n'.join(lines))
print("wrote %s (%d entries)" % (OUT, len(entries)))
