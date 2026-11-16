#!/usr/bin/env python3
"""Generate the SNES cartridge song tables for SD2 / SD3 / SMRPG (docs/133/134 ROM routes).

WHY EMBEDDED STRUCTURE AND NOT ROM OFFSETS FOR THE SONG BYTES: measured — a snapshot's ARAM
song region is NOT a verbatim ROM copy (probe_chunk_diag.py): prefixes match for 93..4602 bytes
and then diverge, because the game assembles the $2000/header region from multiple ROM fragments
plus runtime-written bytes, exactly as FF5's generated-header rationale records ("the eight track
pointers are written by the game"). The FF5 architecture therefore applies: song/header/DIR/
instrument bytes are EMBEDDED from the snapshot corpus; SAMPLES are read from the ROM at
generation-verified offsets (and embedded only when the ROM copy does not verify); the driver
image comes from the ROM once per game.

Per song row:
  title        from the .spc filename (leading "NN " stripped)
  songAram     where the song region begins (SD2: relocation header; SD3/SMRPG: $2000)
  span         embedded blob offsets/length for [song region][DIR page][instrument window]
               ([+zero page for SD2])
  dirPage      DSP DIR page (from the snapshot's DSP $5D)
  samples[42]  (dirStart, romOffset|-1, brrLen, embeddedBlobOffset|-1)

Usage: python tools/make_snescart_tables.py            # all three games
       python tools/make_snescart_tables.py sd2        # one game
"""
from __future__ import annotations
import os, sys, struct, hashlib, collections, zlib, base64

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

GAMES = {
    'sd2': dict(
        folder='SD2SNES', rom='Seiken Densetsu 2 (Japan).sfc',
        # ARAM driver image: dispatch (ARAM $054E) measured at ROM 0x30a98 -> ARAM $0000 = ROM 0x3054A
        driver_rom=0x3054A, driver_aram=0x0000, driver_len=0x1900,
        instr_lo=0x1800, instr_hi=0x18E8, embed_zp=True,
    ),
    'sd3': dict(
        folder='SD3SNES', rom='Seiken Densetsu 3 (Japan).sfc',
        driver_aram=0x0000, driver_len=0x1800,
        instr_lo=0x5E80, instr_hi=0x6000, embed_zp=False,
        # masked VGMTrans ptnLoadSongSD3 (call operands are wildcards)
        load_pat=bytes.fromhex('faf55cfa5cf53f0f0acd00e41a1cfdf50020d6791bf50120d67a1b3d3d'),
        load_mask='x??x??x?' '?xxx?xxx' '??x??x??' 'x??xx',
    ),
    'smrpg': dict(
        folder='SMRPGSNES', rom='Super Mario RPG - Legend of the Seven Stars (USA).sfc',
        driver_aram=0x0000, driver_len=0x1800,
        instr_lo=0x4680, instr_hi=0x4800, embed_zp=False,
        load_pat=bytes.fromhex('faf55f3ffe093f8a048f0806e41d1c5df60020d54c1bf60120d54d1b3d3d'),
        load_mask='x??x??x?' '?x??x?xx' 'x??x??x?' '?x??xx',
    ),
}

# Suzuki command operand widths (VGMTrans SuzukiSnesSeq readEvent), opcode -> operand bytes.
# Notes 0x00-0xC3: 1 byte when durIndex<13 (op/14<13), 2 when durIndex==13.
# SD3 vs BL/SMR differ at F6, FC, FD (and the corpus is SD3 + SMR only).
SUZUKI_CMD_W_COMMON = {}


def _w(op, n):
    SUZUKI_CMD_W_COMMON[op] = n


for _op, _n in [
    (0xC6, 1), (0xC8, 1), (0xCD, 1), (0xCE, 1), (0xCF, 1), (0xD1, 1), (0xD2, 1), (0xD3, 1),
    (0xD4, 1), (0xD9, 1), (0xDA, 1), (0xDB, 1), (0xDC, 1), (0xDD, 1), (0xDE, 1), (0xDF, 1),
    (0xE0, 1), (0xE2, 1), (0xE3, 1), (0xE4, 2), (0xE5, 2), (0xE7, 1), (0xE8, 2), (0xE9, 2),
    (0xEC, 1), (0xED, 1), (0xF0, 2), (0xF1, 3), (0xF2, 1), (0xF4, 2), (0xF5, 3),
    (0xFA, 0), (0xFB, 0),
]:
    _ = _w(_op, _n)

SUZUKI_CMD_W = {
    'sd3': {**SUZUKI_CMD_W_COMMON, 0xF6: 0, 0xFC: 1, 0xFD: 1, 0xFE: 0, 0xFF: 0},
    'smrpg': {**SUZUKI_CMD_W_COMMON, 0xF6: 1, 0xFC: 3, 0xFD: 0, 0xFE: 0, 0xFF: 0},
}


def suzuki_walk_end(aram: bytes, start: int, limit: int, widths: dict) -> int:
    """Walk one Suzuki track with the real width law; return the stop address (capped)."""
    pc = start
    budget = 40000
    visited = set()
    while pc < limit and budget > 0:
        budget -= 1
        if pc in visited:
            return pc  # loop back-edge: stop (the region is covered up to here)
        visited.add(pc)
        op = aram[pc]
        if op == 0xD0:  # END
            return pc + 1
        if op in (0xCD, 0xCE):  # SFX jump: stops the stream
            return pc + 2
        if op <= 0xC3:
            pc += 2 if op // 14 == 13 else 1
            continue
        pc += 1 + widths.get(op, 0)
    return pc


def suzuki_song_end(aram: bytes, lo: int, hi_cap: int, widths: dict, game: str) -> int:
    """[lo, end): from $2000 to the furthest point any header track reaches, capped.

    The cap is max(trackPointers)+0x1800: a runaway walk (a stream with no END the widths
    could not explain) must not drag the whole region into the embedded blob — measured
    once as 15KB/song and a 9.4MB generated header.
    """
    ptrs = [(aram[lo + 2 * t] | (aram[lo + 2 * t + 1] << 8)) for t in range(8)]
    valid = [p for p in ptrs if lo <= p < hi_cap]
    if not valid:
        return lo
    hard_cap = min(hi_cap, max(valid) + 0x1800)
    end = lo
    for p in sorted(valid):
        # Per-track bound: streams are laid out sequentially (headers measured ascending), and a
        # width desync that misses the END opcode must not drag 8KB of junk into the blob — the
        # measured failure mode that produced a 9.4MB generated header.
        track_cap = min(hard_cap, p + 0x800)
        e = suzuki_walk_end(aram, p, track_cap, widths)
        end = max(end, e)
    return max(end, lo)


def aram_of(path: str) -> bytes:
    return open(path, 'rb').read()[0x100:0x10100]


def spc_of(path: str) -> bytes:
    return open(path, 'rb').read()


def dsp_dir_page(raw: bytes) -> int:
    """The sample directory page from the SPC's DSP register block ($5D), NOT ARAM zero page 5D."""
    if len(raw) < 0x10100 + 0x5E:
        return 0
    return raw[0x10100 + 0x5D] << 8


BRR_MAX = 6000


def find_masked(hay: bytes, sig: bytes, mask: str, limit: int = 6):
    mb = [0x00 if c == '?' else 0xFF for c in mask]
    n = len(sig)
    hits, start = [], 0
    while len(hits) < limit:
        found = -1
        for cand in range(start, len(hay) - n):
            if all((not mb[j]) or hay[cand + j] == sig[j] for j in range(n)):
                found = cand
                break
        if found < 0:
            break
        hits.append(found)
        start = found + 1
    return hits


def brr_end(aram: bytes, start: int) -> int:
    addr = start
    for _ in range(BRR_MAX):
        if addr + 9 > 0x10000:
            return 0
        b0 = aram[addr]
        if (b0 >> 4) > 12:
            return 0
        if b0 & 1:
            ln = addr + 9 - start
            # A runaway walk (no real END flag; alignment drift crossed into other data) reaches
            # tens of KB. Real samples in these corpora are well under 12KB — refuse the walk.
            return ln if ln <= 0x3000 else 0
        addr += 9
    return 0


def find_rom(rom: bytes, sig: bytes, mask: str | None = None, limit: int = 6):
    hits, start = [], 0
    mb = [0x00 if c == '?' else 0xFF for c in mask] if mask else [0xFF] * len(sig)
    n = len(sig)
    while len(hits) < limit:
        i = rom.find(sig, start) if all(b == 0xFF for b in mb) else -1
        if all(b == 0xFF for b in mb):
            if i < 0:
                break
        else:
            i = -1
            # masked scan (ROM is <=4MB; fine for generation)
            for cand in range(start, len(rom) - n):
                if all((not mb[j]) or rom[cand + j] == sig[j] for j in range(n)):
                    i = cand
                    break
            if i < 0:
                break
        hits.append(i)
        start = i + 1
    return hits


def sd2_header(aram: bytes):
    """Locate the SD2 relocation header (structural rules; returns (headerAram, size))."""
    for at in range(0x19B0, 0x1C00, 2):
        base = aram[at] | (aram[at + 1] << 8)
        ptrs = [(aram[at + 2 + 2 * t] | (aram[at + 3 + 2 * t] << 8)) for t in range(8)]
        end = aram[at + 0x12] | (aram[at + 0x13] << 8)
        deltas = [(p - base) & 0xFFFF for p in ptrs]
        endd = (end - base) & 0xFFFF
        if endd <= 0x20 or endd > 0x6000:
            continue
        if max(deltas) > endd:
            continue
        starts = [at + 0x14 + d for d in deltas if 0 < d < endd]
        if len(starts) < 3:
            continue
        if starts != sorted(starts):
            continue
        return at, 0x14 + endd
    return None


def title_of(fn: str) -> str:
    stem = os.path.splitext(fn)[0]
    # strip a leading "NN " or "NNN " track number
    parts = stem.split(' ', 1)
    if parts and parts[0].isdigit() and len(parts[0]) <= 3 and len(parts) > 1:
        return parts[1]
    return stem


def generate(game: str) -> str:
    cfg = GAMES[game]
    folder = os.path.join(REPO, cfg['folder'])
    rom_path = os.path.join(folder, cfg['rom'])
    rom = open(rom_path, 'rb').read()

    # driver ROM base: measured for sd2; for suzuki games locate the masked load-song pattern BOTH
    # in a reference snapshot's ARAM (to learn where it lives in the driver) and in the ROM, and
    # derive the mapping from the pair — the driver-relative code offsets differ per game.
    if 'driver_rom' in cfg:
        driver_rom = cfg['driver_rom']
    else:
        ref = None
        for f in sorted(os.listdir(folder)):
            if f.lower().endswith('.spc'):
                ref = aram_of(os.path.join(folder, f))
                break
        aram_hits = find_masked(ref, cfg['load_pat'], cfg['load_mask'])
        rom_hits = find_rom(rom, cfg['load_pat'], cfg['load_mask'])
        if not aram_hits or not rom_hits:
            raise SystemExit(f'{game}: load-song pattern not found in snapshot or ROM')
        driver_rom = rom_hits[0] - aram_hits[0]
        print(f'  {game} driver mapping: ARAM ${aram_hits[0]:04X} <-> ROM 0x{rom_hits[0]:X} -> base 0x{driver_rom:X}')
    # verify the driver mapping once: SD2 dispatch bytes at driver_rom + 0x054E
    if game == 'sd2':
        sig = rom[driver_rom + 0x054E:driver_rom + 0x054E + 5]
        if sig != bytes.fromhex('a8d21cfd f6'.replace(' ', '')):
            raise SystemExit(f'sd2: driver mapping wrong (got {sig.hex()})')

    blob = bytearray()
    rows = []
    stats = collections.Counter()

    spcs = sorted(f for f in os.listdir(folder) if f.lower().endswith('.spc'))
    for fn in spcs:
        raw = spc_of(os.path.join(folder, fn))
        aram = raw[0x100:0x10100]
        dir_page = dsp_dir_page(raw)
        # --- the song's S-DSP echo state (2026-11-15) -------------------------------------------------
        # The driver applies the song's echo config at LOAD, so a synthesised image (which never runs that load)
        # planned an all-zero echo block and the ROM route played dry. The values are per song and live in the
        # driver's zero page ($64..$66 = EDL/EFB/EVOL) plus the DSP's EON/FLG/FIR at capture time; measured from
        # the RUNNING game with the Mesen 2 MCP (title theme: EDL 4 / EFB 106 / EVOL 9 / FLG 0x00) and identical
        # to the same song's snapshot. Captured here so the synthesis can write them into its DSP block.
        dsp = raw[0x10100:0x10100 + 0x80]
        echo = dict(
            edl=dsp[0x7D] & 0x0F,
            efb=dsp[0x0D],
            evol=dsp[0x2C],
            eon=dsp[0x4D],
            flg=dsp[0x6C],
            mvol_l=dsp[0x0C],
            mvol_r=dsp[0x1C],
            fir=[dsp[0x0F + 0x10 * i] for i in range(8)],
        )

        # --- song region ---
        if game == 'sd2':
            hdr = sd2_header(aram)
            if not hdr:
                stats['no_header'] += 1
                continue
            song_lo, song_size = hdr
            # CAP: a stale/large end word must not drag junk into the blob — the decoder reads
            # from the track starts, so max(track delta)+0x1800 covers every stream with margin.
            base = aram[song_lo] | (aram[song_lo + 1] << 8)
            ptrs = [(aram[song_lo + 2 + 2 * t] | (aram[song_lo + 3 + 2 * t] << 8)) for t in range(8)]
            max_delta = max((p - base) & 0xFFFF for p in ptrs)
            song_size = min(song_size, 0x14 + max_delta + 0x1800)
        else:
            song_lo = 0x2000
            song_size = suzuki_song_end(aram, song_lo, min(dir_page, cfg['instr_lo']),
                                        SUZUKI_CMD_W[game], game)
        song = aram[song_lo:song_lo + song_size]

        # --- DIR page (42 entries = 168 bytes) ---
        dir_bytes = aram[dir_page:dir_page + 168]

        # --- instrument window ---
        instr = aram[cfg['instr_lo']:cfg['instr_hi']]

        # --- zero page (sd2 only: dp $7D tempo, $3D octave, $06 jump base, $0C cursors) ---
        zp = aram[0:256] if cfg.get('embed_zp') else b''

        # --- samples: ROM when it verifies, else embedded ---
        # The 42 directory starts bound a slice whose BRR walk cannot find an END: SMRPG 101's slot 20 (start
        # $B3D3) walks into a block whose header byte is >12 and `brr_end` refuses it, so the slot was marked
        # EMPTY and the synthesis wrote nothing there - the image's DIR entry still pointed at $B3D3, so the
        # engine decoded ZEROS past the sample (2808 bytes against the rip's 1125) and the kit piece played as
        # a glitch. The samples are laid out contiguously in ARAM, so the next slot's start IS the slice end;
        # that is the same length the rip's material reports.
        dir_starts = []
        for s in range(42):
            at = dir_page + 4 * s
            dir_starts.append(aram[at] | (aram[at + 1] << 8))
        samples = []
        for s in range(42):
            at = dir_page + 4 * s
            st = aram[at] | (aram[at + 1] << 8)
            ln = brr_end(aram, st) if 0x100 <= st < 0x10000 else 0
            if ln < 18 and 0x100 <= st < 0x10000:
                nxt = min((x for x in dir_starts if x > st), default=0)
                if 18 <= nxt - st <= 0x3000:
                    ln = nxt - st
                    stats['sample_gap_len'] += 1
            if ln < 18:
                samples.append((st, 0, 0, 0))  # empty slot
                continue
            rom_off = -1
            emb_off = -1
            h = rom.find(aram[st:st + 32]) if st + 32 <= 0x10000 else -1
            if h >= 0 and h + ln <= len(rom) and rom[h:h + ln] == aram[st:st + ln]:
                rom_off = h
                stats['sample_rom'] += 1
            else:
                emb_off = len(blob)
                blob.extend(aram[st:st + ln])
                stats['sample_embed'] += 1
            samples.append((st, rom_off, ln, emb_off))

        song_off = len(blob)
        blob.extend(song)
        stats['song_bytes'] += len(song)
        dir_off = len(blob)
        blob.extend(dir_bytes)
        instr_off = len(blob)
        blob.extend(instr)
        zp_off = -1
        if zp:
            zp_off = len(blob)
            blob.extend(zp)

        rows.append(dict(
            title=title_of(fn), song_aram=song_lo, song_off=song_off, song_len=len(song),
            dir_page=dir_page, dir_off=dir_off,
            instr_off=instr_off, zp_off=zp_off, samples=samples, echo=echo,
        ))
        stats['songs'] += 1

    # --- output header ---
    guard = f'SNESCART_{game.upper()}_GENERATED_H'
    out = []
    out.append(f'// Akao Sequencer — {game.upper()} cartridge song table. GENERATED by tools/make_snescart_tables.py.')
    out.append('// GENERATED-PROVENANCE generator-sha256=' + hashlib.sha256(open(os.path.abspath(__file__), 'rb').read()).hexdigest())
    out.append('//')
    out.append(f'// ROM sha256=' + hashlib.sha256(rom).hexdigest()[:16] + ' (first 16 hex; full file is a fixture, never committed)')
    out.append('// DO NOT EDIT. Regenerate with: python tools/make_snescart_tables.py ' + game)
    out.append('//')
    out.append('// WHY THE SONG BYTES ARE EMBEDDED (the FF5 rationale, measured again here): a snapshot\'s ARAM')
    out.append('// song region matches the cartridge only for a 93..4602-byte prefix (probe_chunk_diag.py) — the')
    out.append('// game assembles the region from multiple ROM fragments plus runtime-written bytes. Structure')
    out.append('// comes from the corpus snapshots; samples come from the ROM at generation-verified offsets')
    out.append('// (embedded only when the ROM copy does not verify); the driver image comes from the ROM at')
    out.append('// synthesis time (not stored here).')
    out.append('#pragma once')
    out.append('')
    out.append('#include <array>')
    out.append('#include <cstdint>')
    out.append('#include <string_view>')
    out.append('#include <vector>')
    out.append('')
    out.append(f'namespace akseq::codec::snes {{')
    out.append('')
    out.append(f'inline constexpr std::uint32_t {game.upper()}_DRIVER_ROM = 0x{driver_rom:X}u;')
    out.append(f'inline constexpr std::uint32_t {game.upper()}_DRIVER_ARAM = 0x{cfg["driver_aram"]:X}u;')
    out.append(f'inline constexpr std::uint32_t {game.upper()}_DRIVER_LEN = 0x{cfg["driver_len"]:X}u;')
    out.append(f'inline constexpr std::uint16_t {game.upper()}_INSTR_LO = 0x{cfg["instr_lo"]:X}u;')
    out.append('')
    # base64(zlib(blob)): hex text was 5 chars/byte (a 9MB header); compressed base64 is ~1.3 chars
    # per RAW byte after zlib (the corpora compress ~4-5x), and the decode is one uncompress() at
    # first synthesis.
    b64 = base64.b64encode(zlib.compress(bytes(blob), 9)).decode('ascii')
    out.append(f'inline constexpr std::uint32_t {game.upper()}_BLOB_RAW_LEN = {len(blob)}u;')
    out.append(f'inline constexpr std::string_view {game.upper()}_BLOB_B64 =')
    for i in range(0, len(b64), 100):
        chunk = b64[i:i + 100]
        cont = ';' if i + 100 >= len(b64) else ''
        # ADJACENT literals concatenate; a '+' between them is pointer arithmetic (C2110).
        out.append(f'    "{chunk}"{cont}')
    out.append('')
    out.append(f'inline constexpr std::array<SnescartRomSongRow, {len(rows)}> {game.upper()}_ROM_SONGS{{{{')
    for r in rows:
        elems = ', '.join(f'0x{s[0]:X},{s[1]},{s[2]},{s[3]}' for s in r['samples'])
        title_esc = r['title'].replace('\\', '\\\\').replace('"', '\\"')
        echo = r['echo']
        fir = ', '.join(f'0x{v:X}' for v in echo['fir'])
        out.append(
            '    {' + f'"{title_esc}", 0x{r["song_aram"]:X}u, 0x{r["song_off"]:X}u, 0x{r["song_len"]:X}u, '
            f'0x{r["dir_page"]:X}u, 0x{r["dir_off"]:X}u, 0x{r["instr_off"]:X}u, {r["zp_off"]}, '
            f'0x{echo["edl"]:X}, 0x{echo["efb"]:X}, 0x{echo["evol"]:X}, 0x{echo["eon"]:X}, 0x{echo["flg"]:X}, '
            '{' + fir + '}, '
            f'0x{echo["mvol_l"]:X}, 0x{echo["mvol_r"]:X}, '
            '{' + elems + '}},')
    out.append('}};')
    out.append('')
    out.append(f'}}  // namespace akseq::codec::snes')
    out.append('')
    print(f'{game}: {stats["songs"]} songs, blob {len(blob)} bytes '
          f'(songs {stats.get("song_bytes", 0)} avg {stats.get("song_bytes", 0) // max(1, stats["songs"])}), '
          f'samples rom={stats["sample_rom"]} embed={stats["sample_embed"]}, '
          f'no-header={stats.get("no_header", 0)}, driver_rom=0x{driver_rom:X}')
    return '\n'.join(out)


def main():
    games = sys.argv[1:] or list(GAMES)
    for g in games:
        text = generate(g)
        dest = os.path.join(REPO, 'core', 'include', 'akseq', 'codec', 'snes',
                            f'{g}_cart_songs_generated.h')
        with open(dest, 'w', encoding='utf-8', newline='\n') as fh:
            fh.write(text)
        print(f'  wrote {dest} ({os.path.getsize(dest)} bytes)')


if __name__ == '__main__':
    main()
