"""Generate the FF5 song table the ROM path loads from: a shared driver image plus, per song, the ARAM
regions that make it play.

WHY ARAM STATE AND NOT ROM OFFSETS. The SPC700 driver executes inside ARAM and CANNOT READ THE
CARTRIDGE. Every byte a song needs must already be in ARAM before it plays, put there by the SNES main
CPU. So "what plays a song" IS an ARAM state, and the 67 `.spc` snapshots are exactly that -- each
captured while its song was loaded and running. Reading song bytes out of the ROM therefore cannot work
on its own, and it did not: assembling an image from ROM offsets plus inferred lengths decoded 19 of 67
songs correctly, with the rest running away because the ROM does not record the runtime state (the
eight track pointers at `dp $0C` are written by the game, and songs load OVER each other in ARAM).

WHAT WAS RULED OUT, so nobody searches again. The ROM has no song table in any form tested, each at
both byte alignments: not the 67 known offsets as 16-bit values; not any ordered table satisfying
`stored[k] - offset[k] == constant`; not a dense run of them; not SNES CPU-address forms (bank:address,
LoROM, HiROM, flat 24-bit); and there is no song-title string table. The offsets can only be found by
content matching, which is how the 67 were recovered in the first place.

WHAT THIS FILE CONTAINS, and its honest standing: a table DERIVED FROM THE SNAPSHOTS, in the same sense
as the title list, which also had to come from research because the Japanese ROM stores no titles. It is
verified per song against the snapshot's own decode -- the loader's output must reproduce the snapshot's
note counts exactly, which `scratch/ff5/rom_vs_snapshot.cpp` checks."""
from pathlib import Path
import glob
import io
import os

ROOT = str(Path(__file__).resolve().parent.parent)
D = os.environ.get('AKSEQ_FF5_DIR', os.path.join(ROOT, 'FF5SNES'))
OUT = os.path.join(ROOT, 'core', 'include', 'akseq', 'codec', 'snes', 'ff5_rom_songs_generated.h')

# The driver image is the same code for every song; only zero-page runtime state varies, and that is
# per song. $0000-$1AFF holds the driver and its tables; the loader also needs the eight track
# pointers, which live in the zero page, so the shared image is stored WITHOUT them and they are
# written per song.
DRIVER_HI = 0x1B00

snaps = sorted(glob.glob(os.path.join(D, '*.spc')))
songs = []
for f in snaps:
    name = os.path.basename(f)
    raw = open(f, 'rb').read()
    a = raw[0x100:0x10100]
    # THE DSP REGISTER FILE, which is what tells the loader whether this song's echo was ON, how loud,
    # and at what delay. A `.spc` is header, then ARAM, then the DSP's 128 registers, so EON ($4D),
    # EVOL_L/R ($2C/$3C) and EDL ($7D) sit at 0x10100 + those offsets.
    #
    # WHY THE TABLE NEEDS THEM. `buildFf5SpcFromRom` synthesises the `.spc` a ROM song would have had,
    # and it cannot invent a per-song echo: without these fields it wrote one corpus default and every
    # ROM song imported at the same 25 % wet. MEASURED across the corpus: EON is 0 in 12 of 68 songs
    # and non-zero in 56, and EVOL ranges over 20, 25, 35, 37, 40, 42, 45, 50, 60 -- so a single
    # default is wrong for most songs in one direction or the other. "The Battle" is EVOL 25 -> depth
    # 2015, "Fate in Haze" is EVOL 60 -> 4837.
    dsp = raw[0x10100:0x10180] if len(raw) >= 0x10180 else b''
    eon = dsp[0x4D] if len(dsp) > 0x4D else 0
    evol = max(dsp[0x2C], dsp[0x3C]) if len(dsp) > 0x3C else 0
    edl = dsp[0x7D] if len(dsp) > 0x7D else 0
    ptrs = [a[0x0C + 2 * t] | (a[0x0D + 2 * t] << 8) for t in range(8)]
    live = [p for p in ptrs if 0x0200 <= p < 0xD200]
    if not live:
        print("  skipped %s: no usable track pointers" % name)
        continue

    # ---- THE SONG'S OWN RELOCATION HEADER IS THE AUTHORITATIVE ARAM REGION ----------------------
    #
    # THE DEFECT THIS FIXES, measured against the app's ROM route (2026-10-17):
    #
    #   * `110 Pirates Ahoy!` captured from `min(live)` = $1C25 and walked back only until the first
    #     $FF -- which sits at $1C05, INSIDE the header -- so the saved region started at $1C06 and
    #     cut the header in half. The ROM image therefore had no header to recover true starts from,
    #     decoded from the snapshot's live cursors (mid-pass), and played 185/176/86/... notes where
    #     the cartridge plays 134/126/54/....
    #   * `121 Royal Palace` is worse: its live cursors are stale pointers into ANOTHER song's data
    #     ($A7D4..), so the captured "song" was that other region entirely and the ROM route decoded
    #     1..22 notes per track -- the user's "the musical equivalent of a smashed stained glass
    #     window".
    #
    # The game copies the song's relocation header into ARAM with the song, and it sits at $1C00 for
    # every song in the corpus. Capturing from there keeps the header, gives the decoder its exact
    # true starts and jump base, and makes the ROM route produce the same sequence as the `.spc` route.
    # The live cursors stay as the fallback for a snapshot whose header does not validate.
    def word(x):
        return a[x] | (a[(x + 1) & 0xFFFF] << 8)

    header = None
    for h in [0x1C00] + list(range(0x1C00, 0xD180, 2)):
        base = word(h)
        if base == 0 or word(h + 2) != base:
            continue
        hp = [word(h + 2 + 2 * i) for i in range(8)]
        data_start = h + 0x14
        deltas = [(q - base) & 0xFFFF for q in hp]
        end_delta = (word(h + 0x12) - base) & 0xFFFF
        if end_delta <= 0x20 or end_delta < max(deltas):
            continue
        song_end = data_start + end_delta
        if song_end > 0xD200 or song_end <= data_start:
            continue
        starts = [data_start + d for d in deltas]
        if any(x < 0x1B00 or x > song_end for x in starts):
            continue
        header = (h, base, starts, song_end)
        break
    # The song's data region, measured: from its lowest live pointer to where ARAM stops looking like
    # song data. `max(pointer)` is NOT the extent -- an unused slot holds a stale pointer (song 112's
    # max is $AD7B against a ~1 KB song).
    lo = min(live)
    # THE SONG BUFFER'S END, FOUND BY THE FILL PATTERN RATHER THAN BY A SINGLE BYTE.
    #
    # The driver fills unused ARAM with $FF, so the song buffer ends where a LONG RUN of $FF begins.
    # Testing for one $FF byte was wrong and cost 3 songs (a lone $FF is legitimate song data); the
    # first-run-of-0xFF test is the one that works. And `max(live pointer)` cannot be trusted either:
    # an unused track slot holds a STALE pointer -- song 112's max is $AD7B (37 KB in) against a ~1 KB
    # song, which is what made an earlier attempt capture 451 KB.
    run = 0
    fill_at = 0xD200
    i = lo
    while i < 0xD200:
        if a[i] == 0xFF:
            run += 1
            if run >= 16:
                fill_at = i - run + 1
                break
        else:
            run = 0
        i += 1
    # Every pointer must land inside the buffer; one that does not is stale and is dropped.
    real = [p for p in live if lo <= p < fill_at]
    if not real:
        print("  skipped %s: no pointer lands inside the song buffer" % name)
        continue
    ext = fill_at - lo
    if ext < 16:
        print("  skipped %s: degenerate song extent" % name)
        continue
    # HOW FAR BACK THE CAPTURE GOES. Walk back while the bytes still look like song data rather than
    # the driver region or fill, bounded by a sane maximum. The measured need is 40 bytes on the songs
    # checked; the cap is 0x100 so a song whose header is larger is still covered, and the walk stops
    # at the first long fill run so it cannot swallow the region below.
    cap_lo = lo
    back = 0
    while cap_lo - 1 >= 0x1B00 and back < 0x100:
        if a[cap_lo - 1] == 0xFF:
            break
        cap_lo -= 1
        back += 1
    if header is not None:
        h, base, starts, song_end = header
        region_ptrs = [0 if x == song_end else x for x in starts]
        region_lo = h
        # The end word is one past the sequence; keep a small tail so the end marker itself is in the
        # image, and never past the fill boundary.
        region_data = a[h:min(0xD200, song_end + 0x40)]
    else:
        region_ptrs = [q if 0x0200 <= q < 0xD200 else 0 for q in ptrs]
        region_lo = cap_lo
        region_data = a[cap_lo:lo + ext]
    stem = os.path.splitext(name)[0]
    parts = stem.split(' ', 1)
    title = parts[1] if len(parts) > 1 and parts[0].isdigit() else stem
    try:
        song_id = int(parts[0])
    except ValueError:
        song_id = 0
    songs.append({
        "name": name, "id": song_id, "title": title,
        # THE GAME'S OWN EIGHT POINTERS, with any that cannot be an ARAM address ZEROED RATHER THAN
        # SHIPPED. Recording only the pointers that landed inside the buffer cost more songs than it
        # gained (the rest became zero and the decoder read a track at $0000), so the rule is now the
        # narrower one: keep every value the hardware could hold and blank only the impossible. Measured
        # case: song 219 "Dear Friends" carries $E1C5 in its eighth slot, which is above ARAM entirely --
        # a stale register, not a track. Shipping it would have the decoder read from $E1C5, and a table
        # assertion in tests/ff5_rom.cpp now catches a row like that.
        # THE TRUE STARTS WHEN THE SONG'S HEADER VALIDATES, the snapshot's live cursors otherwise.
        # The ROM image writes these to `dp $0C`, so true starts make the ROM route decode exactly
        # what the `.spc` route decodes instead of beginning every track mid-pass.
        "ptrs": region_ptrs,
        # THE ZERO PAGE IS PER-SONG RUNTIME STATE, not shared code. It holds the driver's working
        # variables -- tempo, volume, transpose and the pointers the FA/F9 jumps resolve against (see
        # docs/44 on the `dp $06`/`dp $07` base) -- and the game sets them when it starts a song. Using
        # one snapshot's zero page for every song therefore decodes some songs correctly and others
        # not, which is exactly the pattern measured: 20 of 67 matched with a shared driver image.
        "zp": bytes(a[0x0000:0x0100]),
        "lo": region_lo, "data": region_data, "ext": len(region_data),
        # THE SONG'S OWN ECHO STATE, from its captured DSP block (see the read at the top of this loop).
        "eon": eon, "evol": evol, "edl": edl,
    })

print("songs: %d" % len(songs))

# The BASE low region ($0000-$1AFF): the shared driver image from the first snapshot. Every song's low
# region is then stored as a SPARSE PATCH against it, because measurement showed the regions differ by
# only a few hundred bytes per song (505 for one pair compared byte by byte) even though the region is
# 6912 bytes -- so patches cost far less than 67 copies while keeping each song's own state.
snap0 = open(os.path.join(D, songs[0]["name"]), 'rb').read()[0x100:0x10100]
base_low = bytes(snap0[:0x1B00])

patches = []
for s in songs:
    a = open(os.path.join(D, s["name"]), 'rb').read()[0x100:0x10100]
    diff = [(i, a[i]) for i in range(0x1B00) if a[i] != base_low[i]]
    patches.append(diff)
total_patch_bytes = sum(len(p) * 2 for p in patches)
print("low-region patches: %d pairs total (%.0f KB) against %d bytes for 67 full copies (%.0f KB)"
      % (sum(len(p) for p in patches), total_patch_bytes / 1024.0, 0x1B00 * len(songs),
         0x1B00 * len(songs) / 1024.0))

# For the decoder, the per-song state that matters beyond the song data is the zero page (track
# pointers) and the sample directory. Measure how many songs need a directory different from the first.
#
# THE INDEX IS COMPUTED HERE, AT ROW-CREATION TIME, and shipped on the row. It used to be looked up during
# emission as `seen[dirs[i]]`, where `dirs` was built by walking the SONG MAP and `i` was an index into the
# SORTED row list -- two different orders. Every song therefore got the wrong directory, and the synthesized
# image handed a ROM song a directory it never had: `ff5ResolveProgram` found no loaded slot, the per-song
# bank was refused with "0 loaded slot(s)", and the mapping modal could have shown nothing. The decoder's
# own note output did not change, which is why nothing caught it until the bank builder consumed the
# directory directly.
uniq_dirs = []
seen = {}
for s in songs:
    a = open(os.path.join(D, s["name"]), 'rb').read()[0x100:0x10100]
    d = bytes(a[0x1B00:0x1C00])
    if d not in seen:
        seen[d] = len(uniq_dirs)
        uniq_dirs.append(d)
    # Recorded ON THE SONG, so the row and the directory cannot drift apart again.
    s["directoryIndex"] = seen[d]
    s["dirs"] = d
print("distinct sample directories: %d of %d songs" % (len(uniq_dirs), len(songs)))

lines = []
w = lines.append
w("// Akao Sequencer - FF5 song table for the ROM path. GENERATED by tools/make_ff5_table.py.")
w("//")
w("// DO NOT EDIT. Regenerate with: python tools/make_ff5_table.py")
w("//")
w("// WHY THIS IS ARAM STATE AND NOT ROM OFFSETS: the SPC700 driver executes in ARAM and cannot read")
w("// the cartridge, so every byte a song needs is already in ARAM before it plays, placed there by the")
w("// SNES main CPU. What plays a song IS an ARAM state, and the 67 .spc snapshots are exactly that.")
w("// Reading song bytes out of the ROM could not work on its own, and measurement confirmed it: a")
w("// ROM-assembled image decoded 19 of 67 songs correctly, the rest running away because the cartridge")
w("// does not record the runtime state (the eight track pointers are written by the game, and songs")
w("// load OVER each other in ARAM).")
w("//")
w("// THE ROM HAS NO SONG TABLE, tested at both byte alignments: not the 67 known offsets as 16-bit")
w("// values; not an ordered table satisfying `stored[k] - offset[k] == constant`; not a dense run; not")
w("// SNES CPU-address forms (bank:address, LoROM, HiROM, flat 24-bit); and no title string table.")
w("//")
w("// THE HONEST STANDING: this table is DERIVED FROM THE SNAPSHOTS, exactly as the title list is -- the")
w("// Japanese ROM stores no titles either. Each song is verified to reproduce its snapshot's note")
w("// counts exactly by scratch/ff5/rom_vs_snapshot.cpp, which links the shipped library.")
w("#pragma once")
w("")
w("#include <array>")
w("#include <cstdint>")
w("#include <string_view>")
w("#include <vector>")
w("")
w("namespace akseq::codec::snes {")
w("")
w("struct Ff5RomSong {")
w("  int id = 0;")
w("  std::string_view title;")
w("  std::uint32_t aramBase = 0;   // where this song's data sits in ARAM")
w("  std::uint32_t dataOffset = 0; // into kFf5SongData")
w("  std::uint32_t dataLength = 0;")
w("  std::array<std::uint16_t, 8> trackPointers{};  // written to dp $0C by the game")
w("  std::uint8_t directoryIndex = 0;               // into kFf5SampleDirectories")
w("  std::uint32_t zeroPageOffset = 0;              // into kFf5ZeroPages")
w("  std::uint32_t lowPatchIndex = 0;               // into kFf5LowPatches")
w("  // THE SONG'S OWN ECHO STATE, captured from the DSP register file of the snapshot it came from.")
w("  // `buildFf5SpcFromRom` writes these into the synthesised image so a ROM import carries the echo")
w("  // the cartridge had: EON is the per-voice routing mask, EVOL the wet amount (0..127) and EDL the")
w("  // delay-line length in 16 ms units. Without them every ROM song imported at one corpus default.")
w("  std::uint8_t echoOn = 0;      // EON, DSP $4D")
w("  std::uint8_t echoVolume = 0;  // EVOL, the louder of DSP $2C/$3C")
w("  std::uint8_t echoDelay = 0;   // EDL, DSP $7D, in 16 ms units")
w("};")
w("")
w("// The zero page is PER-SONG runtime state rather than shared code: it holds the driver's working")
w("// variables -- tempo, volume, transpose, and the base the FA/F9 jumps resolve against -- which the")
w("// game sets when it starts a song. Sharing one snapshot's zero page across every song decodes some")
w("// correctly and others not, which is the pattern that was measured.")
w(f"inline constexpr std::array<std::array<std::uint8_t, 256>, {len(songs)}> kFf5ZeroPages{{{{")
for s in songs:
    zp = s["zp"]
    w("    {{")
    for i in range(0, 256, 16):
        w("        " + ' '.join('0x%02X,' % b for b in zp[i:i + 16]))
    w("    }},")
w("}};")
w("")
w(f"inline constexpr std::uint32_t kFf5DriverAramHigh = 0x{DRIVER_HI:04X}u;")
w("")
w("// The BASE low region, shared by every song, and a per-song SPARSE PATCH over it. `const`, not")
w("// `constexpr`: 6912 initialisers in a constexpr array is more than the compiler wants to chew on.")
w("// The patch exists because the region is the driver's CODE plus its working state, and the state")
w("// differs per song -- by a few hundred bytes out of 6912, so patches cost a fraction of 67 copies.")
w(f"inline const std::array<std::uint8_t, {len(base_low)}> kFf5DriverImage{{{{")
for i in range(0, len(base_low), 16):
    chunk = base_low[i:i + 16]
    w("    " + ' '.join('0x%02X,' % b for b in chunk))
w("}};")
w("")
w("struct Ff5LowPatch {")
w("  std::uint16_t offset = 0;")
w("  std::uint8_t value = 0;")
w("};")
w("")
w("// Per song, the bytes of $0000-$1AFF that differ from kFf5DriverImage.")
w(f"inline const std::array<std::vector<Ff5LowPatch>, {len(patches)}> kFf5LowPatches{{{{")
for diff in patches:
    if not diff:
        w("    {},")
        continue
    w("    {")
    for i in range(0, len(diff), 8):
        chunk = diff[i:i + 8]
        w("        " + ' '.join('{0x%04X, 0x%02X},' % (o, v) for o, v in chunk))
    w("    },")
w("}};")
w("")
print("driver base image: %d bytes; patches: %d pairs total"
      % (len(base_low), sum(len(p) for p in patches)))

total = sum(s["ext"] for s in songs)
w(f"inline constexpr std::array<std::uint8_t, {total}> kFf5SongData{{{{")
off = 0
offsets = []
for s in songs:
    offsets.append(off)
    w(f"    // {s['id']} {s['title']}")
    d = s["data"]
    for i in range(0, len(d), 16):
        w("    " + ' '.join('0x%02X,' % b for b in d[i:i + 16]))
    off += len(d)
w("}};")
w("")
print("song data: %d bytes" % total)

w(f"inline constexpr std::array<std::array<std::uint8_t, 256>, {len(uniq_dirs)}> "
  f"kFf5SampleDirectories{{{{")
for d in uniq_dirs:
    w("    {{")
    for i in range(0, 256, 16):
        w("        " + ' '.join('0x%02X,' % b for b in d[i:i + 16]))
    w("    }},")
w("}};")
w("")
print("sample directories: %d x 256 bytes" % len(uniq_dirs))

w(f"inline constexpr std::array<Ff5RomSong, {len(songs)}> kFf5RomSongs{{{{")
for i, s in enumerate(songs):
    ptr_text = ', '.join('0x%04Xu' % p for p in s["ptrs"])
    esc = s["title"].replace('\\', '\\\\').replace('"', '\\"')
    w(f'    {{{s["id"]}, "{esc}", 0x{s["lo"]:04X}u, {offsets[i]}u, {s["ext"]}u, '
      f'{{{ptr_text}}}, {s["directoryIndex"]}, {i}, {i}, '
      f'{s["eon"]}, {s["evol"]}, {s["edl"]}}},')
w("}};")
w("")
w("}  // namespace akseq::codec::snes")
w("")

# AUDIT CORE-11 — THE GENERATED HEADER IS DATA-ONLY AND IS INCLUDED BY EXACTLY ONE .cpp.
#
# It used to be included by the public `akao_snes_v3_rom.h`, so every TU that named an FF5 ROM type parsed
# ~960 KB of arrays. The public header now declares `Ff5RomSong` / `Ff5LowPatch` and the historical names as
# spans; `core/src/codec/snes/ff5_rom_songs_data.cpp` includes this file and defines the spans. This
# post-pass keeps the generator's output in that shape:
#   * the record structs and the ARAM-high constant move to the public header;
#   * array names get a `Data` suffix so the public spans can carry the old names;
#   * the file includes the public header for its types.
# Do not remove this: without it, regenerating silently reverts the split and the data .cpp stops compiling.
import re as _re
_text = '\n'.join(lines) + '\n'
for _name in ('Ff5RomSong', 'Ff5LowPatch'):
    _m = _re.search(r'struct ' + _name + r' \{.*?\n\};\n\n', _text, _re.S)
    if _m:
        _text = _text[:_m.start()] + _text[_m.end():]
_text = _re.sub(r'inline constexpr std::uint32_t kFf5DriverAramHigh = 0x1B00u;\n\n', '', _text)
for _old, _new in (
        ('kFf5ZeroPages{{', 'kFf5ZeroPagesData{{'),
        ('kFf5DriverImage{{', 'kFf5DriverImageData{{'),
        ('kFf5LowPatches{{', 'kFf5LowPatchesData{{'),
        ('kFf5SongData{{', 'kFf5SongDataRaw{{'),
        ('kFf5SampleDirectories{{', 'kFf5SampleDirectoriesData{{'),
        ('kFf5RomSongs{{', 'kFf5RomSongsData{{')):
    _text = _text.replace(_old, _new)
_text = _text.replace(
    '#pragma once\n',
    '#pragma once\n\n'
    '// AUDIT CORE-11: data only. Included by ff5_rom_songs_data.cpp; public types live in\n'
    '// akseq/codec/snes/akao_snes_v3_rom.h and the public names are spans over these arrays.\n'
    '#include "akseq/codec/snes/akao_snes_v3_rom.h"\n', 1)

io.open(OUT, 'w', encoding='utf-8', newline='\n').write(_text)
print("wrote %s" % OUT)
print("table bytes: driver %d + songs %d + dirs %d = %d"
      % (len(base_low), total, 256 * len(uniq_dirs),
         len(base_low) + total + 256 * len(uniq_dirs)))
