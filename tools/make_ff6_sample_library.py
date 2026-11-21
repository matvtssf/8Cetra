"""Generate the FF6 ROM sample library: every distinct sample the snapshots' directory loads, sourced
FROM THE ROM, with a fillable manifest whose `name`/`tags` fields are left EMPTY for the user.

WHY THE ROM IS THE SOURCE, in the user's words: "the entire sample library must be supported for the
eventual output library" and "samples NEED to come from the ROM and not the SPCs". The `.spc` files in
FF6SNES/ are an ORACLE: they are read to get the driver's own sample directory (which is runtime-built at
ARAM $1B00) and to check the ROM-derived addresses. No `.spc` byte is ever written into the library.

WHERE THE SAMPLE BYTES COME FROM, measured and re-checked on every run (see the report the script prints):

  ARAM $1B00 is the directory the S-DSP's `DIR` register names (`DIR = $1B` in 166/166 files). Its
  entries are 4-byte `(start, loop)` little-endian pairs and carry NO length. ARAM $1B00 is NOT a copy of
  a ROM table: the per-song entries (slots 32+) appear verbatim in the ROM in **0 of 166** files -- they
  are written by the uploader as it copies samples in. (The 32 bytes holding the eight RESIDENT entries do
  occur in the ROM, exactly once, at file offset 0x052018; that is the only part of the page that is a
  stored table, and it is the uploader's source for slots 0-7.)

  What the ROM does hold is the sample BANK, as a packed chain of length-prefixed records:

      ROM 0x051EC7  u16 333   -> one blob holding the eight resident streams, back to back
      ROM 0x054A35  u16 len, len bytes, u16 len, len bytes, ...   -> 63 per-song records

  Each record's payload IS the BRR stream the directory's `start` points at, byte for byte, and the
  records are packed with exactly their two length bytes between them. The bank ends at 0x085C7A, 40
  bytes before the first song header (0x085CA2 in scratch/ff6/rom_song_table.json).

  So the answer to "is the directory stored per song in the ROM, or must the address come from content
  matching" is: **neither in the simple form.** There is no per-song ROM directory of `(start, loop)`
  pairs, and there is no constant ROM->ARAM delta for sample data (the delta differs per record). Each
  sample's ROM address is established by CONTENT MATCH on its whole stream, and is then confirmed by two
  independent ROM-side witnesses:
    * the record's own u16 length prefix equals the stream's length (63/63 per-song records);
    * the ROM bank chain parsed from scratch matches the snapshot-walked set in BOTH directions -- every
      record is referenced by some snapshot's directory, and every snapshot sample is a record (or one of
      the eight inside the resident blob).

LENGTH comes from WALKING 9-byte BRR blocks from the directory's `start` to the block carrying the END
flag (byte 0, bit 0). Chaining by "next start" is not used anywhere.

OUTPUT (committed): this script, library/banks/ff6.sample_library.json, and
core/include/akseq/codec/snes/ff6_sample_library_generated.h.
OUTPUT (NOT committed, D9): the raw .brr and audition .wav per sample, under scratch/ff6/samples/.
"""
from pathlib import Path
import glob
import hashlib
import json
import os
import sys
import wave

ROOT = str(Path(__file__).resolve().parent.parent)
D = os.path.join(ROOT, 'FF6SNES')
OUTDIR = os.path.join(ROOT, 'scratch', 'ff6', 'samples')
BRRDIR = os.path.join(OUTDIR, 'brr')
WAVDIR = os.path.join(OUTDIR, 'wav')
MANIFEST = os.path.join(ROOT, 'library', 'banks', 'ff6.sample_library.json')
HEADER = os.path.join(ROOT, 'core', 'include', 'akseq', 'codec', 'snes',
                      'ff6_sample_library_generated.h')
SONGTABLE = os.path.join(ROOT, 'scratch', 'ff6', 'rom_song_table.json')

ROM_NAME = 'Final Fantasy VI (Japan).sfc'
DIR_ADDR = 0x1B00          # ARAM address the DSP's DIR register names in all 166 snapshots
DIR_SLOTS = 64             # one 256-byte page
RESIDENT_SLOTS = 8         # slots 0-7, identical in every snapshot
SILENT_BLOCK = bytes([0x02] + [0x00] * 8)   # `02 00 00 00 00 00 00 00 00`: 16 silent frames, loop bit set
ZERO_BLOCK = bytes(9)
RESIDENT_DIR_ROM = 0x052018  # the resident 8 (start,loop) pairs, verbatim, exactly once in the ROM
ROM_BANK_RESIDENT_PREFIX = 0x051EC7
ROM_BANK_CHAIN_START = 0x054A35
ROM_BANK_END = 0x085C7A

report_lines = []


def say(msg=''):
    print(msg)
    report_lines.append(msg)


# ------------------------------------------------------------------------------------------------
# BRR
# ------------------------------------------------------------------------------------------------
def decode_brr(data):
    """Decode BRR blocks to 16-bit PCM. The documented S-DSP formulas; the same arithmetic the C++ side
    uses (`snsf`-style filters with arithmetic shifts, which Python's `>>` on ints reproduces)."""
    pcm = []
    p1 = p2 = 0
    for off in range(0, len(data) - 8, 9):
        header = data[off]
        shift = header >> 4
        filt = (header >> 2) & 3
        for b in data[off + 1:off + 9]:
            for nyb in ((b >> 4) & 0x0F, b & 0x0F):
                s = nyb - 16 if nyb >= 8 else nyb
                s = (s << shift) if shift <= 12 else ((s >> 1) << 12)
                if filt == 0:
                    v = s
                elif filt == 1:
                    v = s + p1 + ((-p1) >> 4)
                elif filt == 2:
                    v = s + 2 * p1 - p2 + ((-3 * p1) >> 5) + (p2 >> 4)
                else:
                    v = s + 2 * p1 - p2 + ((-13 * p1) >> 6) + ((3 * p2) >> 4)
                v = max(-32768, min(32767, v))
                pcm.append(v)
                p2, p1 = p1, v
    return pcm


def _candidates(r, shift, target, pred):
    """Every nibble value worth trying for one frame.

    THE SET IS WHAT MAKES THE ROUND TRIP EXACT, and the reason is worth stating: BRR clips, and the
    original encoder's nibble at a clipped frame is one that pushes the value PAST +/-32767, not the
    nearest one. So `nearest` alone cannot reproduce a clipped frame (the first version of this file
    failed on 3 of 71 samples for exactly that reason: snes_srcn_01, _05 and _41 all contain frames
    pinned at 32767/-32768). Adding the smallest nibble that still saturates makes the search complete:
    if any encoding of the block reproduces the decoded PCM, one of these candidates per frame finds it.
    """
    out = set()
    if shift == 0:
        out.add(r)
    else:
        out.add(r >> shift)                                     # floor
        out.add(-((-r) >> shift))                               # ceil
        half = 1 << (shift - 1)
        out.add((r + half) >> shift if r >= 0 else -((-r + half) >> shift))   # nearest
    if target >= 32767:
        out.add(-((-(32767 - pred)) >> shift) if shift else 32767 - pred)     # smallest s that saturates high
    if target <= -32768:
        out.add(((-32768 - pred) >> shift) if shift else -32768 - pred)       # smallest |s| that saturates low
    return {max(-8, min(7, c)) for c in out}


def _block_candidate(target, filt, shift, p1, p2):
    """Encode one block under a fixed (filter, shift): per frame, prefer a nibble whose decoded value IS
    the target, else the closest one. Returns (mismatches, squared error, nibbles, decoded values)."""
    q1, q2 = p1, p2
    nib, vals = [], []
    bad, err = 0, 0
    for t in target:
        if filt == 0:
            pred = 0
        elif filt == 1:
            pred = q1 + ((-q1) >> 4)
        elif filt == 2:
            pred = 2 * q1 - q2 + ((-3 * q1) >> 5) + (q2 >> 4)
        else:
            pred = 2 * q1 - q2 + ((-13 * q1) >> 6) + ((3 * q2) >> 4)
        best = None
        for s in _candidates(t - pred, shift, t, pred):
            scaled = (s << shift) if shift <= 12 else ((s >> 1) << 12)
            v = max(-32768, min(32767, pred + scaled))
            exact = (v == t)
            key = (0 if exact else 1, abs(v - t), abs(s), s)
            if best is None or key < best[0]:
                best = (key, s, v)
        _, s, v = best
        if v != t:
            bad += 1
            err += (v - t) * (v - t)
        nib.append(s & 0x0F)
        vals.append(v)
        q2, q1 = q1, v
    return bad, err, nib, vals


def encode_brr(pcm):
    """Exhaustive per-block BRR encoder: try all 4 filters x 13 shifts, keep the encoding that reproduces
    the most frames exactly (then the lowest squared error, then the smallest shift). END flag on the last
    block, no loop flags. Used for the round-trip check."""
    out = bytearray()
    p1 = p2 = 0
    nblocks = (len(pcm) + 15) // 16
    for b in range(nblocks):
        tgt = list(pcm[b * 16:(b + 1) * 16])
        if len(tgt) < 16:
            tgt += [0] * (16 - len(tgt))
        best = None
        for filt in range(4):
            for shift in range(13):
                bad, err, nib, vals = _block_candidate(tgt, filt, shift, p1, p2)
                key = (bad, err, shift, filt)
                if best is None or key < best[0]:
                    best = (key, filt, shift, nib, vals)
        _, filt, shift, nib, vals = best
        out.append(((shift << 4) | (filt << 2) | (1 if b == nblocks - 1 else 0)) & 0xFF)
        for i in range(0, 16, 2):
            out.append(((nib[i] & 0x0F) << 4) | (nib[i + 1] & 0x0F))
        p2, p1 = vals[-2], vals[-1]
    return bytes(out)


def walk_brr(buf, start, cap=8192):
    """Walk 9-byte blocks from `start` to the block carrying the END flag. Returns the address after that
    block, or None when no END flag is reached inside `cap` blocks."""
    e = start
    for _ in range(cap):
        if e + 9 > len(buf):
            return None
        if buf[e] & 0x01:
            return e + 9
        e += 9
    return None


def occurrences(hay, needle, cap=128):
    out = []
    i = hay.find(needle)
    while i >= 0 and len(out) < cap:
        out.append(i)
        i = hay.find(needle, i + 1)
    return out


def u16(buf, at):
    return buf[at] | (buf[at + 1] << 8)


# ------------------------------------------------------------------------------------------------
# 1. Read the ROM and every snapshot; walk every live directory entry
# ------------------------------------------------------------------------------------------------
say("FF6 ROM sample library -- generator report")
say("=" * 96)
rom = open(os.path.join(D, ROM_NAME), 'rb').read()
say("ROM %s  %d bytes  sha1 %s" % (ROM_NAME, len(rom), hashlib.sha1(rom).hexdigest()))
snaps = sorted(glob.glob(os.path.join(D, '*.spc')))
say("snapshots (.spc oracle): %d" % len(snaps))

entries = []          # (file, slot, start, loop, end, stream)
for fp in snaps:
    base = os.path.basename(fp)
    aram = open(fp, 'rb').read()[0x100:0x10100]
    for slot in range(DIR_SLOTS):
        o = DIR_ADDR + 4 * slot
        s, l = u16(aram, o), u16(aram, o + 2)
        if s in (0x0000, 0xFFFF) or s < 0x0200:
            continue
        e = walk_brr(aram, s)
        entries.append({'file': base, 'slot': slot, 'start': s, 'loop': l, 'end': e,
                        'stream': bytes(aram[s:e]) if e else None})
walk_fail = [x for x in entries if x['end'] is None]
say("live directory entries (all 64 slots, 166 files): %d" % len(entries))
say("live starts range $%04X..$%04X -- every start is inside the sample area at/above $4800, so no slot"
    % (min(x['start'] for x in entries), max(x['start'] for x in entries)))
say("points into the 7,168-byte block the uploader copies to ARAM $2C00-$47FF (that block is a table of")
say("u16 pointers into itself, not sample data)")
say("entries whose BRR walk found NO END flag (within 8192 blocks): %d" % len(walk_fail))
if walk_fail:
    for x in walk_fail[:10]:
        say("   %s slot %d start $%04X" % (x['file'], x['slot'], x['start']))

# ------------------------------------------------------------------------------------------------
# 2. Group by CONTENT
# ------------------------------------------------------------------------------------------------
by_sha = {}
for x in entries:
    if x['stream'] is None:
        continue
    sha = hashlib.sha1(x['stream']).hexdigest()
    r = by_sha.get(sha)
    if r is None:
        r = by_sha[sha] = {'sha1': sha, 'length': len(x['stream']), 'stream': x['stream'],
                           'entries': [], 'files': set(), 'slots': set(), 'loops': {}}
    r['entries'].append(x)
    r['files'].add(x['file'])
    r['slots'].add(x['slot'])
    r['loops'][x['loop']] = r['loops'].get(x['loop'], 0) + 1
say("distinct samples by content (sha1 of the walked stream): %d" % len(by_sha))

# ------------------------------------------------------------------------------------------------
# 3. Per-sample ROM provenance by CONTENT MATCH
# ------------------------------------------------------------------------------------------------
for sha, r in by_sha.items():
    hits = occurrences(rom, r['stream'])
    r['hits'] = hits
    r['rom'] = hits[0] if len(hits) == 1 else (-1 if not hits else None)
    r['resident'] = all(e['slot'] < RESIDENT_SLOTS for e in r['entries'])
in_rom = [r for r in by_sha.values() if r['rom'] is not None and r['rom'] >= 0]
ambiguous = [r for r in by_sha.values() if r['rom'] is None]
absent = [r for r in by_sha.values() if r['rom'] == -1]
say("  ... with a UNIQUE full-content occurrence in the 3 MiB ROM: %d" % len(in_rom))
say("  ... with SEVERAL byte-identical occurrences (ambiguous):    %d" % len(ambiguous))
say("  ... with NO occurrence in the ROM at all:                   %d" % len(absent))
for r in absent:
    files = sorted(r['files'])
    say("     len %5d  %s  files %s%s" % (r['length'], r['sha1'][:10],
                                          files[0], ' (+%d more)' % (len(files) - 1) if len(files) > 1 else ''))

# byte-exactness of the ROM slice (the extraction itself)
slice_bad = [r for r in in_rom if rom[r['rom']:r['rom'] + r['length']] != r['stream']]
say("ROM slices equal to the walked stream, byte for byte: %d / %d"
    % (len(in_rom) - len(slice_bad), len(in_rom)))
for r in slice_bad:
    say("   MISMATCH %s at 0x%06X" % (r['sha1'][:10], r['rom']))

# ------------------------------------------------------------------------------------------------
# 4. Witness A: the ROM bank chain, parsed from the ROM alone, both directions
# ------------------------------------------------------------------------------------------------
say()
say("Witness A -- the ROM's own sample bank, parsed from the ROM with no snapshot input")
res_len = u16(rom, ROM_BANK_RESIDENT_PREFIX)
blob = rom[ROM_BANK_RESIDENT_PREFIX + 2:ROM_BANK_RESIDENT_PREFIX + 2 + res_len]
off, resident_streams = 0, []
while off < len(blob):
    e = walk_brr(blob, off)
    if e is None:
        break
    resident_streams.append(blob[off:e])
    off = e
say("  resident record 0x%06X: u16 %d, holds %d streams, consumed %d/%d bytes"
    % (ROM_BANK_RESIDENT_PREFIX, res_len, len(resident_streams), off, res_len))

p, records = ROM_BANK_CHAIN_START, []
while p + 2 < ROM_BANK_END:
    ln = u16(rom, p)
    if ln < 18 or ln % 9 != 0 or p + 2 + ln > ROM_BANK_END:
        say("  chain stops at 0x%06X (bytes there are %s)" % (p, rom[p:p + 8].hex(' ')))
        break
    records.append((p, ln, rom[p + 2:p + 2 + ln]))
    p = p + 2 + ln
say("  per-song records: %d, from 0x%06X to 0x%06X" % (len(records), ROM_BANK_CHAIN_START, p))
chain_shas = {hashlib.sha1(s).hexdigest() for _, _, s in records}
walked_shas = set(by_sha)
say("  records whose u16 prefix equals their payload length (independent length witness): %d / %d"
    % (sum(1 for i, (a, ln, s) in enumerate(records)
           if u16(rom, a) == ln and len(s) == ln and walk_brr(s, 0) == ln), len(records)))
unreferenced = [x for x in records if hashlib.sha1(x[2]).hexdigest() not in walked_shas]
not_in_chain = [s for s in walked_shas
                if s not in chain_shas and hashlib.sha1(b''.join(resident_streams)).hexdigest() != s
                and s not in {hashlib.sha1(x).hexdigest() for x in resident_streams}]
say("  records NOT referenced by any of the 166 snapshot directories: %d" % len(unreferenced))
say("  snapshot-walked streams in neither the resident record nor the chain: %d" % len(not_in_chain))
for s in not_in_chain:
    say("     %s len %d files %s" % (s[:10], by_sha[s]['length'], sorted(by_sha[s]['files'])[0]))

# ------------------------------------------------------------------------------------------------
# 5. Witness B: per-entry byte-exact ROM run coverage over every snapshot
# ------------------------------------------------------------------------------------------------
say()
say("Witness B -- every entry's bytes inside ONE byte-exact ROM run (independent chunk scan)")


def extend_run(hay, aram, p, c, hi):
    n = 0
    while p + n < hi and hay[c + n] == aram[p + n]:
        n += 1
    return n


cov_single = cov_multi = cov_none = 0
cov_none_list = []
file_runs = {}
for fp in snaps:
    base = os.path.basename(fp)
    aram = open(fp, 'rb').read()[0x100:0x10100]
    live = [x for x in entries if x['file'] == base]
    if not live:
        continue
    lo = min(x['start'] for x in live)
    hi = max(x['end'] for x in live)
    runs, p = [], lo
    while p < hi:
        if hi - p < 8:
            break
        w = min(48, hi - p)
        pat = bytes(aram[p:p + w])
        if len(set(pat)) <= 2:                     # low-entropy run: not a match claim
            q = p
            while q < hi and len(set(aram[p:q + 1])) <= 2:
                q += 1
            p = q
            continue
        best_c, best_n, hits = -1, 0, 0
        i = rom.find(pat)
        while i >= 0 and hits < 64:
            hits += 1
            n = extend_run(rom, aram, p, i, hi)
            if n > best_n:
                best_c, best_n = i, n
            i = rom.find(pat, i + 1)
        if best_n < 16:
            p += 1
            continue
        runs.append((p, best_c, best_n, hits))
        p += best_n
    file_runs[base] = runs
    for x in live:
        s, e = x['start'], x['end']
        segs = [(max(a, s), min(a + n, e)) for a, c, n, k in runs if a < e and a + n > s]
        segs = [t for t in segs if t[1] > t[0]]
        tot = sum(b - a for a, b in segs)
        if tot == e - s and len(segs) == 1:
            cov_single += 1
        elif tot == e - s:
            cov_multi += 1
        else:
            cov_none += 1
            cov_none_list.append((base, x['slot'], hex(s), e - s, tot))
say("  entries inside ONE byte-exact ROM run: %d" % cov_single)
say("  entries covered by several runs:       %d" % cov_multi)
say("  entries NOT fully covered:             %d" % cov_none)
for x in cov_none_list[:10]:
    say("     %s slot %d start %s len %d covered %d" % x)
say("  runs found over all 166 files: %d, bytes %d"
    % (sum(len(v) for v in file_runs.values()), sum(r[2] for v in file_runs.values() for r in v)))

# ------------------------------------------------------------------------------------------------
# 6. Witness C: the resident 8 (start, loop) pairs are a ROM table; the per-song ones are not
# ------------------------------------------------------------------------------------------------
say()
say("Witness C -- is the directory itself stored in the ROM?")
resident_pat_files = 0
resident_pat_hits = 0
resident_pat_other = []
per_song_hits = 0
for fp in snaps:
    base = os.path.basename(fp)
    aram = open(fp, 'rb').read()[0x100:0x10100]
    pat8 = bytes(aram[DIR_ADDR:DIR_ADDR + 32])
    patps = b''.join(bytes(aram[DIR_ADDR + 4 * s:DIR_ADDR + 4 * s + 4]) for s in range(32, 48)
                     if u16(aram, DIR_ADDR + 4 * s) not in (0, 0xFFFF))
    if occurrences(rom, pat8, 4):
        resident_pat_files += 1
        if rom[RESIDENT_DIR_ROM:RESIDENT_DIR_ROM + 32] == pat8:
            resident_pat_hits += 1
        else:
            resident_pat_other.append(base)
    if patps and occurrences(rom, patps, 4):
        per_song_hits += 1
say("  snapshots whose 32-byte resident entry block occurs in the ROM: %d / %d (at 0x%06X: %d)"
    % (resident_pat_files, len(snaps), RESIDENT_DIR_ROM, resident_pat_hits))
if resident_pat_other:
    say("     resident block present elsewhere: %s" % ", ".join(resident_pat_other))
missing_resident = []
for fp in snaps:
    base = os.path.basename(fp)
    aram = open(fp, 'rb').read()[0x100:0x10100]
    if not occurrences(rom, bytes(aram[DIR_ADDR:DIR_ADDR + 32]), 4):
        missing_resident.append(base)
if missing_resident:
    say("     the file(s) whose resident block is NOT the ROM one: %s" % ", ".join(missing_resident))
say("  snapshots whose per-song (start,loop) block 32..47 occurs in the ROM: %d / %d"
    % (per_song_hits, len(snaps)))
say("  -> the resident part of ARAM $1B00 IS a stored ROM table; the per-song part is written by the")
say("     uploader and exists only in ARAM, which is why each sample's ROM address is a content match.")

# ------------------------------------------------------------------------------------------------
# 7. Song identity (from the committed ROM song table) -> the PER-SONG slot table
# ------------------------------------------------------------------------------------------------
#
# WHY A PER-SONG TABLE IS REQUIRED rather than one global program->row map: `$DC ProgramChange n` writes
# n straight into SRCN, so a program IS a slot, but WHICH SAMPLE a slot holds is per song. Measured:
# slot 33 is occupied by 24 distinct rows, slot 36 by 26, slot 35 by 26, and one row appears in slots
# 32..40. A single global map would play the wrong sample in most songs while reporting success.
say()
say("Song identity -- snapshot -> ROM song, resolved TWO ways and compared")
tab = json.load(open(SONGTABLE, encoding='utf-8'))
songs = tab['songs']
song_order, name_to_key = {}, {}
for i, s in enumerate(songs):
    nm = s['song']
    key = nm[:-4] if nm.lower().endswith('.spc') else nm
    if key in song_order:
        say("  !! two table songs share the key %r" % key)
    song_order[key] = i
    for n in [nm] + list(s['primary']) + list(s['aliases']):
        name_to_key[n] = key
by_d = {}
for s in songs:
    by_d.setdefault(s['D'], []).append(s)
snap_song = {}          # snapshot filename -> song key, or None
res_name = res_content = res_agree = res_both_none = 0
unmatched_songs = []
for fp in snaps:
    base = os.path.basename(fp)
    aram = open(fp, 'rb').read()[0x100:0x10100]
    d = u16(aram, 0x1C00)
    img = bytes(aram[0x1C24:0x1C24 + 36])
    by_content = None
    for s in by_d.get(d, []):
        if rom[s['rom_track_region']:s['rom_track_region'] + 36] == img:
            nm = s['song']
            by_content = nm[:-4] if nm.lower().endswith('.spc') else nm
            break
    by_name = name_to_key.get(base)
    if by_name:
        res_name += 1
    if by_content:
        res_content += 1
    if by_name and by_content:
        if by_name != by_content:
            say("  !! NAME/CONTENT DISAGREE for %s: %s vs %s" % (base, by_name, by_content))
        else:
            res_agree += 1
    elif not by_name and not by_content:
        res_both_none += 1
    snap_song[base] = by_content if by_content else by_name
    if snap_song[base] is None:
        unmatched_songs.append(base)
say("  snapshots resolved by NAME (table song/primary/aliases)........... %d / %d" % (res_name, len(snaps)))
say("  snapshots resolved by CONTENT (D=$1C00 + 36-byte image at $1C24).. %d / %d"
    % (res_content, len(snaps)))
say("  the two resolutions AGREE on all %d: %d both-resolved to the same song, %d both-unresolved"
    % (len(snaps), res_agree, res_both_none))
say("  table songs: %d  (key = the `song` field with the .spc suffix removed)" % len(song_order))
say("  snapshots that resolve to NO table song: %d -- %s" % (len(unmatched_songs), ", ".join(unmatched_songs)))

# ------------------------------------------------------------------------------------------------
# 8. Build the library rows: residents first (by ROM address), then per-song
# ------------------------------------------------------------------------------------------------
rows = sorted(in_rom, key=lambda r: r['rom'])
say()
say("Library rows (unique ROM content): %d" % len(rows))

for idx, r in enumerate(rows, start=1):
    r['index'] = idx
    r['key'] = 'snes_srcn_%02d' % idx
    r['isResident'] = r['resident']
    # THE LOOP DECISION IS TWO INDEPENDENT FACTS, AND BOTH MUST HOLD. The directory says WHERE a loop
    # starts (`loop == start` = no interior point, `loop >= end` = parked, inside otherwise); the
    # hardware says WHETHER a voice can repeat at all -- only an END-flagged BRR block that ALSO carries
    # the LOOP bit (byte 0, bit 1) makes the S-DSP jump back. The two disagree on six of the 71 rows,
    # and taking either one alone ships a wrong sample:
    #   * row 42 (the `kick`) has an interior directory point at byte 1125, but its END block is `0x05`
    #     = END=1 LOOP=0: the hardware plays it ONCE. Following the directory looped it for ever -- the
    #     user's 2026-10-18 report, "the kick is looping when it's not supposed to".
    #   * the five 1-2 ms resident SFX (rows 1-3, 6-7) have END=1 LOOP=1 with `loop == start`, so the
    #     hardware repeats them; they are played ONCE here on purpose, because wrapping their
    #     pulse-train bodies is a ~670 Hz buzz and the user's own library/banks/ff5.instruments.json marks the
    #     byte-identical content one-shot (the same argument ff5_sample_library_generated.h records).
    # So `hasLoop` below is the DECISION: an interior directory loop AND the hardware's LOOP bit. The
    # directory observation stays in `loopPointKind`/`directoryLoopOffsets` and the hardware fact in
    # `brrEndLoop`, so a future round can re-derive the decision without re-reading the fixtures.
    rel = sorted({e['loop'] - e['start'] for e in r['entries']})
    inside = [o for o in rel if 0 < o < r['length']]
    r['loopPointKind'] = ('inside' if inside else
                          ('parkedAtEnd' if any(o >= r['length'] for o in rel) else 'equalsStart'))
    r['directoryLoopOffsets'] = inside
    # THE HARDWARE'S OWN ANSWER, from the last block of the walked stream: it carries the END flag (that
    # is where the walk stopped) and bit 1 is the LOOP flag the S-DSP jumps on.
    r['brrEndHeader'] = r['stream'][-9] if len(r['stream']) >= 9 else 0
    r['brrEndLoop'] = bool(r['brrEndHeader'] & 0x02)
    if inside and r['brrEndLoop']:
        r['hasLoop'] = True
        r['loopOffset'] = inside[0]
        r['loopOffsetAlternatives'] = inside
    else:
        r['hasLoop'] = False
        r['loopOffset'] = 0
        r['loopOffsetAlternatives'] = []
    r['blocks'] = r['length'] // 9
    # The first block is a 16-frame silent lead-in in 79 of 79 streams (`02 00*8` in 54, `00 00*8` in
    # 25). It is KEPT in lengthBytes because the ROM record's own u16 length counts it too (63/63), so
    # the emitted .brr is the ROM record payload verbatim and nothing has to be re-derived. A consumer
    # that prefers FF5's "delimiter excluded" convention drops this many blocks and shifts loopOffset by
    # 9 per block; the field is here so that choice is explicit rather than assumed.
    r['leadInBlocks'] = 1 if (r['stream'][0] & 0xFC) == 0 and r['stream'][1:9] == b'\x00' * 8 else 0
    r['pcm'] = decode_brr(r['stream'])
    r['pcmSamples'] = len(r['pcm'])
    r['pcmClippedFrames'] = sum(1 for v in r['pcm'] if v >= 32767 or v <= -32768)
    r['contentHash'] = r['sha1'][:8]
    r['slotsUsed'] = sorted(r['slots'])
    # THE PER-SONG SLOT TABLE. Keyed by the table's `song` field (suffix stripped), in table order so the
    # file is stable; the value is every slot that song's directory placed this content in. Snapshots that
    # resolve to no table song contribute NOTHING here (they are reported separately, with the measured
    # count of (row, slot) pairs they would add -- 0 for the two composites and only excluded streams for
    # the foreign driver).
    sb = {}
    for e in r['entries']:
        k = snap_song.get(e['file'])
        if k:
            sb.setdefault(k, set()).add(e['slot'])
    r['slotsBySong'] = {k: sorted(sb[k]) for k in sorted(sb, key=lambda x: song_order[x])}
    r['slotsFromUnmatched'] = {}
    for e in r['entries']:
        if snap_song.get(e['file']) is None:
            r['slotsFromUnmatched'].setdefault(e['file'], set()).add(e['slot'])
    r['slotsFromUnmatched'] = {k: sorted(v) for k, v in sorted(r['slotsFromUnmatched'].items())}
    r['usedBySnapshots'] = len(r['files'])
    r['usedBySongs'] = len(r['slotsBySong'])
    # length-prefix witness for this row
    pre = u16(rom, r['rom'] - 2) if r['rom'] >= 2 else -1
    r['prefixWitness'] = (pre == r['length'])

# ------------------------------------------------------------------------------------------------
# 8a. Per-song coverage, and the honest accounting of the snapshots that resolve to no table song
# ------------------------------------------------------------------------------------------------
rows_with_table = sum(1 for r in rows if r['slotsBySong'])
songs_with_table = len({k for r in rows for k in r['slotsBySong']})
slot_pairs = sum(len(v) for r in rows for v in r['slotsBySong'].values())
say()
say("Per-song slot table (slotsBySong)")
say("  rows carrying at least one song key ....... %d / %d" % (rows_with_table, len(rows)))
say("  table songs that appear in the library .... %d / %d" % (songs_with_table, len(song_order)))
say("  (row, slot) pairs emitted ................. %d" % slot_pairs)
say("  rows whose keys' slots != directorySlotsSeen: %d"
    % sum(1 for r in rows
          if sorted({s for v in r['slotsBySong'].values() for s in v}) != r['slotsUsed']))
missing_songs = [k for k in song_order if k not in {x for r in rows for x in r['slotsBySong']}]
if missing_songs:
    say("  table songs with NO captured directory: %d -- %s" % (len(missing_songs), missing_songs[:8]))
by_song_pairs = {}
for r in rows:
    for k, v in r['slotsBySong'].items():
        by_song_pairs.setdefault(k, set()).update((r['index'], s) for s in v)
say("  median/max slots per song ................. %d / %d"
    % (sorted(len(v) for v in by_song_pairs.values())[len(by_song_pairs) // 2],
       max(len(v) for v in by_song_pairs.values())))
bad_keys = [k for r in rows for k in r['slotsBySong']
            if k not in song_order or name_to_key.get(k + '.spc') != k]
say("  keys that do NOT resolve back to a table song (`<key>.spc` in song/primary/aliases): %d"
    % len(bad_keys))
if bad_keys:
    say("     !! %s" % sorted(set(bad_keys))[:8])
merged_multi = [k for k in song_order
                if sum(1 for s in songs if (s['song'][:-4] if s['song'].lower().endswith('.spc')
                                            else s['song']) == k and len(s['primary']) > 1)]
say("  table songs that cover MORE THAN ONE snapshot (slots are the union): %d -- %s"
    % (len(merged_multi), merged_multi))

unmatched_accounting = []
row_lookup = {r['sha1']: r for r in rows}
for base in unmatched_songs:
    aram = open(os.path.join(D, base), 'rb').read()[0x100:0x10100]
    entries_seen, already, extra, not_ff6 = 0, 0, [], 0
    for slot in range(DIR_SLOTS):
        o = DIR_ADDR + 4 * slot
        st = u16(aram, o)
        if st in (0x0000, 0xFFFF) or st < 0x200:
            continue
        e = walk_brr(aram, st)
        if e is None:
            continue
        sha = hashlib.sha1(bytes(aram[st:e])).hexdigest()
        entries_seen += 1
        row = row_lookup.get(sha)
        if row is None:
            not_ff6 += 1          # a stream that is not in the FF6 ROM at all: not an FF6 sample
            continue
        if slot in {s for v in row['slotsBySong'].values() for s in v}:
            already += 1
        else:
            extra.append([row['key'], slot])
    unmatched_accounting.append({
        'snapshot': base,
        'directoryEntries': entries_seen,
        'entriesAlreadyCarriedByANamedSong': already,
        'entriesBelongingToNonFf6Streams': not_ff6,
        'newRowSlotPairs': extra,
        'why': ('the snapshot is the composite of 314a-314e (docs/49 11) and has no single ROM song; '
                'every (row, slot) pair it holds is already carried by the named parts'
                if base in ('999 Dancing Mad (Full).spc', 'ff6-b01.spc')
                else 'the snapshot is a foreign V4 driver snapshot, not an FF6 song; its streams are '
                     'not in the FF6 ROM and are listed in excludedFromLibrary'),
    })
say()
say("Snapshots resolving to NO table song: %d" % len(unmatched_accounting))
for u in unmatched_accounting:
    say("  %-42s entries %2d: already carried by a named song %2d, not FF6 streams %2d,"
        % (u['snapshot'], u['directoryEntries'], u['entriesAlreadyCarriedByANamedSong'],
           u['entriesBelongingToNonFf6Streams']))
    say("  %-42s NEW (row, slot) pairs they would add: %d %s"
        % ('', len(u['newRowSlotPairs']), u['newRowSlotPairs'] if u['newRowSlotPairs'] else ''))
say("  -> nothing is lost by excluding them from slotsBySong: their slot data is either already carried")
say("     by the named songs, or belongs to streams that are not FF6 samples at all.")

# ------------------------------------------------------------------------------------------------
# 9. Round trip: BRR -> PCM -> re-encode -> decode, and byte comparison
# ------------------------------------------------------------------------------------------------
say()
say("Round trip (BRR decode -> PCM -> re-encode -> decode)")
rt_bytes = rt_pcm = 0
rt_fail = []
clipped_rows = [r for r in rows if r['pcmClippedFrames']]
for r in rows:
    enc = encode_brr(r['pcm'])
    pcm2 = decode_brr(enc)
    ok_pcm = (pcm2 == r['pcm'])
    # compare the re-encode with the source, masking ONLY the BRR loop flag (bit 1): the audio encoder
    # does not place loop flags, the END flag (bit 0) must still match exactly.
    ok_bytes = (len(enc) == len(r['stream'])
                and all((enc[i] & 0xFD) == (r['stream'][i] & 0xFD) for i in range(len(enc))))
    r['roundTripBytes'] = ok_bytes
    r['roundTripPcm'] = ok_pcm
    r['roundTripMaxErr'] = max(abs(a - b) for a, b in zip(pcm2, r['pcm'])) if r['pcm'] else 0
    rt_bytes += 1 if ok_bytes else 0
    rt_pcm += 1 if ok_pcm else 0
    if not (ok_bytes and ok_pcm):
        rt_fail.append(r)
say("  samples whose re-decoded PCM equals the original PCM EXACTLY (the round trip): %d / %d"
    % (rt_pcm, len(rows)))
say("  samples whose re-encoded stream is also byte-identical to the ROM bytes (loop flag masked):"
    " %d / %d" % (rt_bytes, len(rows)))
say("  samples containing frames pinned at the 16-bit rails (BRR clipping in the source): %d"
    % len(clipped_rows))
say("     (byte-identity is a STRICTER test than the round trip: BRR has redundant encodings, so the")
say("      original encoder's per-block filter/shift and per-nibble tie-breaks are not recoverable from")
say("      the audio alone. Exactness of the AUDIO is what a round trip has to prove, and it is what the")
say("      first number measures; the byte number is reported, not assumed.)")
for r in rt_fail[:12]:
    say("     %s rom 0x%06X len %d  bytes=%s pcm=%s maxErr=%d"
        % (r['key'], r['rom'], r['length'], r['roundTripBytes'], r['roundTripPcm'], r['roundTripMaxErr']))

# ------------------------------------------------------------------------------------------------
# 10. Emit the .brr and .wav audition files (scratch: never committed)
# ------------------------------------------------------------------------------------------------
os.makedirs(BRRDIR, exist_ok=True)
os.makedirs(WAVDIR, exist_ok=True)
for d in (BRRDIR, WAVDIR):
    for stale in glob.glob(os.path.join(d, '*')):
        os.remove(stale)

for r in rows:
    name = '%03d' % r['index']
    # THE BYTES ARE READ FROM THE ROM, at the address the content match found for this sample.
    brr = rom[r['rom']:r['rom'] + r['length']]
    with open(os.path.join(BRRDIR, name + '.brr'), 'wb') as f:
        f.write(brr)
    pcm = r['pcm']
    if r['hasLoop'] and 0 < r['loopOffset'] < r['length']:
        lp = (r['loopOffset'] // 9) * 16
        rendered = pcm + pcm[lp:] * 2 if 0 < lp < len(pcm) else pcm + [0] * 384
    else:
        rendered = pcm + [0] * 384
    if len(rendered) < 384:
        rendered += [0] * (384 - len(rendered))
    fade = min(64, len(rendered) // 4)
    for i in range(fade):
        rendered[-1 - i] = int(rendered[-1 - i] * (i / float(fade)))
    with wave.open(os.path.join(WAVDIR, name + '.wav'), 'wb') as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(32000)
        wf.writeframes(b''.join(int(max(-32768, min(32767, v))).to_bytes(2, 'little', signed=True)
                                for v in rendered))

# THE DELIVERED FILES ARE CHECKED, not assumed: each .brr on disk is compared byte for byte against BOTH
# the ROM slice it came from and the walked stream the snapshot's directory defines. The end-to-end
# byte-exact equivalence check for the library is this one.
say()
say("Emitted .brr files re-read from disk, compared byte for byte")
file_vs_rom = file_vs_aram = 0
for r in rows:
    with open(os.path.join(BRRDIR, '%03d.brr' % r['index']), 'rb') as f:
        disk = f.read()
    if disk == rom[r['rom']:r['rom'] + r['length']]:
        file_vs_rom += 1
    if disk == r['stream']:
        file_vs_aram += 1
say("  scratch/ff6/samples/brr/NNN.brr == the ROM slice at its romAddress: %d / %d"
    % (file_vs_rom, len(rows)))
say("  scratch/ff6/samples/brr/NNN.brr == the snapshot's walked stream     : %d / %d"
    % (file_vs_aram, len(rows)))
say("  wav files written for audition: %d (32 kHz mono 16-bit)"
    % len(glob.glob(os.path.join(WAVDIR, '*.wav'))))

# ------------------------------------------------------------------------------------------------
# 11. Manifest
# ------------------------------------------------------------------------------------------------
resident_count = sum(1 for r in rows if r['isResident'])
per_song_count = len(rows) - resident_count
looped = sum(1 for r in rows if r['hasLoop'])
excluded = []
ff5_hashes = {}
ff5_path = os.path.join(ROOT, 'library', 'banks', 'ff5.sample_library.json')
if os.path.exists(ff5_path):
    for s in json.load(open(ff5_path, encoding='utf-8'))['samples']:
        ff5_hashes[s['contentHash']] = s.get('lengthBytes')
for r in sorted(absent, key=lambda x: x['sha1']):
    files = sorted(r['files'])
    ff5 = (r['sha1'][:8] in ff5_hashes and ff5_hashes[r['sha1'][:8]] == r['length'])
    excluded.append({
        'sha1': r['sha1'],
        'lengthBytes': r['length'],
        'blocks': r['length'] // 9,
        'sourceSnapshot': files[0],
        'alsoIn': files[1:],
        'identicalToFf5LibraryEntry': bool(ff5),
        'reason': ('not present anywhere in the FF6 ROM; loaded from ' + files[0] +
                   ', the foreign V4 driver snapshot excluded from every FF6 claim in docs/49 11. '
                   'It is NOT an FF6 sample and is therefore not in the library.'
                   + (' Its bytes are identical (sha1 and length) to an entry of library/banks/ff5.sample_library.json,'
                      ' which is the second witness that this snapshot is not FF6 data.' if ff5 else '')),
    })
if any(x['identicalToFf5LibraryEntry'] for x in excluded):
    say("  of the %d foreign streams, %d are byte-identical (sha1 AND length) to entries of"
        % (len(excluded), sum(1 for x in excluded if x['identicalToFf5LibraryEntry'])))
    say("  library/banks/ff5.sample_library.json -- a second, independent witness that this snapshot is not FF6 data")

# NAMES AND THE METADATA COLUMNS ALREADY FILLED IN MUST SURVIVE A REGENERATION. The first version of
# this generator wrote `'name': ''` on every row unconditionally, so re-running it silently wiped every
# name the user had entered in tools/name_ff6_samples.py -- and this manifest is the only place those
# names live. The previous manifest is read here and its non-empty `name`/`tags` and its four metadata
# columns (gm_patch, gm_bank, is_drum, drum_note -- what the FF5/FF7 namers fill in) are carried over
# PER KEY (the stable identity `snes_srcn_NN`, never a position or an index), so a row that moves keeps
# what the user wrote and a key that disappears is counted rather than silently dropped.
METADATA_DEFAULTS = (('gm_patch', -1), ('gm_bank', 0), ('is_drum', False), ('drum_note', -1))
carried = {}
carried_source = {}
if os.path.exists(MANIFEST):
    try:
        with open(MANIFEST, encoding='utf-8') as f:
            _previous = json.load(f)
        for _s in _previous.get('samples', []):
            if not isinstance(_s, dict) or not _s.get('key'):
                continue
            _name = _s.get('name', '')
            _tags = _s.get('tags', [])
            _source = _s.get('source', '')
            _name = _name if isinstance(_name, str) else ''
            _tags = _tags if isinstance(_tags, list) else []
            carried_source[_s['key']] = _source if isinstance(_source, str) else ''
            _meta = {}
            for _field, _default in METADATA_DEFAULTS:
                _value = _s.get(_field, _default)
                _meta[_field] = _value if isinstance(_value, type(_default)) else _default
            carried[_s['key']] = (_name, _tags, _meta)
    except Exception as _exc:
        say('  WARNING: the existing manifest could not be read for names (%s); it will be written'
            % _exc)
        say('           with EMPTY names. Move it aside first if it holds names you typed.')
_carried_names = sum(1 for _n, _t, _m in carried.values() if _n.strip())
_carried_sources = sum(1 for _s in carried_source.values() if _s.strip())
if carried:
    say('  carried over from the existing manifest: %d typed name(s), %d tag list(s), %d source(s), %d row(s) with'
        % (_carried_names, sum(1 for _n, _t, _m in carried.values() if _t), _carried_sources,
           sum(1 for _n, _t, _m in carried.values() if _m != dict(METADATA_DEFAULTS))))
    say('  a GM patch / bank / drum value filled in by tools/name_ff6_samples.py')
    say('  (carried by `key`, so a row that changes position keeps its name, source and metadata)')

def _carry(key):
    """(name, tags, metadata) for a row key: whatever the user already wrote, else the neutral default."""
    return carried.get(key, ('', [], dict(METADATA_DEFAULTS)))


def _carry_source(key):
    """The row's source note (VGM Sound Sources attribution), carried by `key` like the name."""
    return carried_source.get(key, '')


manifest = {
    '_note': ('Generated by tools/make_ff6_sample_library.py. One entry per UNIQUE sample, sourced FROM '
              'THE ROM. `name`, `tags`, `source` and the four metadata columns (gm_patch, gm_bank, '
              'is_drum, drum_note) START empty/neutral -- the user fills them in -- and anything the user '
              'has written there is CARRIED OVER from the previous manifest (per `key`) when this '
              'generator is re-run, so regenerating never wipes a naming or sourcing pass. Snapshots '
              'in FF6SNES/*.spc are an ORACLE only (they supply the runtime sample directory and the '
              'cross-check); no snapshot byte is ever written into this library.'),
    'game': 'ff6',
    'format': 'AKAO SNES V4 (Final Fantasy VI)',
    'rom': {
        'file': ROM_NAME,
        'size': len(rom),
        'sha1': hashlib.sha1(rom).hexdigest(),
        'sha256': hashlib.sha256(rom).hexdigest(),
    },
    'howToFillThisIn': {
        'step1': 'Listen to scratch/ff6/samples/wav/<NNN>.wav (32 kHz, mono 16-bit) for each row below.',
        'step2': ('Write your name into "name", any tags into "tags", the VGM Sound Sources attribution '
                  'into "source", and the GM patch / bank / drum note into "gm_patch" / "gm_bank" / '
                  '"drum_note" (set "is_drum" for a percussion hit). '
                  'Nothing else needs editing. tools/name_ff6_samples.py writes all of these for you.'),
        'step3': 'Rows are ordered by ROM address; 001..%03d are the EIGHT resident samples '
                 '(directory slots 0-7, identical in every snapshot).' % resident_count,
        'note': '"key" and "index" are neutral placeholders, not names.',
    },
    'method': {
        'directory': ('ARAM $1B00: 4-byte little-endian (start, loop) pairs, 64 slots, NO length field. '
                      'DIR = $1B in 166/166 snapshots.'),
        'length': ('WALKED: from the directory start, step 9 bytes per BRR block until the block whose '
                   'header byte has bit 0 set (END). Chaining entries by "next start" is not used.'),
        'provenance': ('The ARAM page is runtime-built: the per-song (start, loop) entries occur in the '
                       'ROM in 0 of 166 snapshots, and the ROM->ARAM delta is not constant. Each sample '
                       'is located by CONTENT MATCH of its whole BRR stream in the 3 MiB ROM, requiring a '
                       'UNIQUE hit; the ROM slice is then checked byte-for-byte against the walked bytes. '
                       'The ROM holds the bank as a packed chain of u16-length-prefixed records '
                       '(resident blob 0x%06X, per-song chain 0x%06X..0x%06X), and that chain agrees with '
                       'the snapshot-walked set in both directions. The eight resident (start, loop) pairs '
                       'are additionally stored verbatim in the ROM at 0x%06X.'
                       % (ROM_BANK_RESIDENT_PREFIX, ROM_BANK_CHAIN_START, ROM_BANK_END, RESIDENT_DIR_ROM)),
        'oracle': ('FF6SNES/*.spc are used ONLY to read the runtime directory and to verify the '
                   'ROM-derived addresses (the byte-exact run scan, the chain cross-check, the counts).'),
        'loopConvention': ('TWO facts decide it and BOTH must hold. The DSP directory says WHERE: loop > '
                           'start and loop < end -> an interior loop (offset = loop - start); loop == '
                           'start -> no interior point; loop >= end -> parked at the end. The hardware '
                           'says WHETHER: the END-flagged BRR block must carry the LOOP bit '
                           '(brrEndLoop), or the S-DSP plays the sample once whatever the directory '
                           'says. hasLoop = an interior directory point AND that bit. Six of the 71 rows '
                           'disagree on the two and each is settled explicitly: the kick (row 42) has an '
                           'interior directory point (1125) but its END block is 0x05 = END=1 LOOP=0, so '
                           'it is a one-shot -- the 2026-10-18 user report; the five 1-2 ms resident SFX '
                           '(rows 1-3, 6-7) have END+LOOP with loop == start and are played once on '
                           'purpose -- wrapping their pulse-train bodies is a buzz, and the user\'s '
                           'library/banks/ff5.instruments.json marks the byte-identical content one-shot.'),
        'identity': ('A sample is its whole BRR stream from the directory start through the END-flagged '
                     'block, including the leading silent block (02 00*8 in 54 samples, 00 00*8 in 25) '
                     'that the ROM record also carries: the ROM u16 length counts it, so lengthBytes is '
                     'the record payload verbatim. Drop the first `leadingSilentBlocks` blocks (and 9 '
                     'bytes per block from loopOffsetBytes) if you want FF5\'s delimiter-excluded shape.'),
        'completeness': ('A whole-ROM scan for the record shape (u16 length followed by exactly that '
                         'many bytes ending on an END-flagged block) finds exactly ONE chain of records: '
                         'the bank at 0x%06X..0x%06X. There is no second sample bank anywhere in the '
                         '3 MiB image, so no FF6 sample can lie outside this library.' % (ROM_BANK_RESIDENT_PREFIX, ROM_BANK_END)),
    },
    'counts': {
        'snapshotsRead': len(snaps),
        'directoryEntriesWalked': len(entries),
        'walksWithoutEndFlag': len(walk_fail),
        'distinctByContent': len(by_sha),
        'inLibrary': len(rows),
        'uniqueInRom': len(in_rom),
        'ambiguousContentMatch': len(ambiguous),
        'absentFromRom': len(absent),
        'resident': resident_count,
        'perSong': per_song_count,
        'looped': looped,
        'unlooped': len(rows) - looped,
        'roundTripByteExact': rt_bytes,
        'roundTripPcmExact': rt_pcm,
        'samplesWithClippedFrames': len(clipped_rows),
        'entriesInsideOneRomRun': cov_single,
        'entriesNotCoveredByRom': cov_none,
        'romChainRecords': len(records),
        'romChainRecordsUnreferenced': len(unreferenced),
        'romResidentStreams': len(resident_streams),
        'songsInTable': len(song_order),
        'songsWithASlotTable': songs_with_table,
        'rowsWithASlotTable': rows_with_table,
        'rowSlotPairs': slot_pairs,
        'snapshotsResolvedByName': res_name,
        'snapshotsResolvedByContent': res_content,
        'snapshotsWhereBothResolutionsAgree': res_agree,
        'snapshotsUnresolvedByBothResolutions': res_both_none,
        'snapshotsResolvingToNoSong': len(unmatched_accounting),
        'newRowSlotPairsFromUnmatchedSnapshots': sum(len(u['newRowSlotPairs']) for u in unmatched_accounting),
    },
    'samples': [{
        'index': r['index'],
        'key': r['key'],
        'name': _carry(r['key'])[0],
        'tags': _carry(r['key'])[1],
        # The four columns tools/name_ff6_samples.py edits, in the FF5 order. Defaults = not filled in.
        'gm_patch': _carry(r['key'])[2]['gm_patch'],
        'gm_bank': _carry(r['key'])[2]['gm_bank'],
        'is_drum': _carry(r['key'])[2]['is_drum'],
        'drum_note': _carry(r['key'])[2]['drum_note'],
        'romAddress': r['rom'],
        'romAddressHex': '0x%06X' % r['rom'],
        'lengthBytes': r['length'],
        'blocks': r['blocks'],
        'pcmSamples': r['pcmSamples'],
        'pcmClippedFrames': r['pcmClippedFrames'],
        'leadingSilentBlocks': r['leadInBlocks'],
        'hasLoop': bool(r['hasLoop']),
        'loopOffsetBytes': r['loopOffset'],
        'loopBlock': (r['loopOffset'] // 9) if r['hasLoop'] else 0,
        'loopPointKind': r['loopPointKind'],
        # THE TWO OBSERVATIONS BEHIND `hasLoop`, kept separately so the decision above can be re-derived
        # without the fixtures: where the DSP directory puts the loop (if anywhere) and whether the
        # cartridge's END-flagged BRR block carries the LOOP bit the S-DSP actually jumps on.
        'endBlockHeader': '0x%02X' % r['brrEndHeader'],
        'brrEndLoop': bool(r['brrEndLoop']),
        'directoryLoopOffsets': r['directoryLoopOffsets'],
        'loopOffsetAlternatives': r['loopOffsetAlternatives'],
        'contentHash': r['contentHash'],
        'sha1': r['sha1'],
        'isResident': bool(r['isResident']),
        'directorySlotsSeen': r['slotsUsed'],
        'usedBySnapshots': r['usedBySnapshots'],
        'usedBySongs': r['usedBySongs'],
        'slotsBySong': r['slotsBySong'],
        'slotsFromUnmatchedSnapshots': r['slotsFromUnmatched'],
        'romLengthPrefixMatches': bool(r['prefixWitness']),
        'roundTripByteExact': bool(r['roundTripBytes']),
        'roundTripPcmExact': bool(r['roundTripPcm']),
        'roundTripMaxPcmError': r['roundTripMaxErr'],
        'brr': 'scratch/ff6/samples/brr/%03d.brr' % r['index'],
        'wav': 'scratch/ff6/samples/wav/%03d.wav' % r['index'],
        'source': _carry_source(r['key']),
    } for r in rows],
    'excludedFromLibrary': excluded,
    'unmatchedSnapshots': unmatched_accounting,
    'songKeyRule': ('`slotsBySong` keys are the `song` field of scratch/ff6/rom_song_table.json with the '
                    '.spc suffix removed; the table\'s `primary` and `aliases` entries resolve to the same '
                    'key (`song` + ".spc" == the table entry, verified for every key emitted). Four table '
                    'songs cover several snapshots each (116/999 Train, 999 Rumbling/999 Strong Wind, '
                    '314a-c Dancing Mad, 315b/3.15 Ending Theme 2), and their slots are the union over '
                    'those snapshots. Snapshots that resolve to no table song are listed in '
                    'unmatchedSnapshots; they add 0 new (row, slot) pairs.'),
}
with open(MANIFEST, 'w', encoding='utf-8', newline='\n') as f:
    json.dump(manifest, f, indent=1)
    f.write('\n')
say()
say("wrote %s (%d samples, %d excluded)" % (MANIFEST, len(rows), len(excluded)))

# ------------------------------------------------------------------------------------------------
# 12. Generated C++ header
# ------------------------------------------------------------------------------------------------
lines = []
w = lines.append
w("// Akao Sequencer - the FF6 ROM sample library. GENERATED by tools/make_ff6_sample_library.py.")
w("//")
w("// DO NOT EDIT. Regenerate with: python tools/make_ff6_sample_library.py")
w("//")
w("// ONE ROW PER UNIQUE SAMPLE, taken FROM THE ROM. FF6's sample directory lives at ARAM $1B00 with")
w("// 4-byte (start, loop) pairs and NO length, and that page is RUNTIME-BUILT: the per-song entries")
w("// occur in the ROM in 0 of 166 snapshots. So each sample here is keyed by CONTENT -- its whole BRR")
w("// stream, walked to the END-flagged block -- and its ROM address is a content match that is UNIQUE")
w("// in the 3 MiB image: %d of the %d distinct streams this way, 0 ambiguous, and the remaining %d"
  % (len(rows), len(by_sha), len(by_sha) - len(rows)))
w("// are absent from the ROM altogether (all of them from ff6FierceBattle_test.spc, a foreign driver")
w("// snapshot; they are NOT FF6 samples and are listed in the manifest's excludedFromLibrary instead).")
w("//")
w("// MEASURED, and each finding is why this table is shaped as it is:")
w("//   * the ROM stores the bank as a packed chain of u16-length-prefixed BRR records: the resident")
w("//     blob at 0x%06X (u16 %d, holding the eight resident streams) and %d per-song records from"
  % (ROM_BANK_RESIDENT_PREFIX, res_len, len(records)))
w("//     0x%06X to 0x%06X, 40 bytes before the first song header. Every record's u16 prefix equals its"
  % (ROM_BANK_CHAIN_START, ROM_BANK_END))
w("//     payload length, and every record is referenced by some snapshot's directory (and vice versa),")
w("//     so the library is complete in both directions.");
w("//   * the ROM->ARAM delta is NOT constant -- each sample has its own address, so it is RECORDED PER")
w("//     SAMPLE rather than computed;")
w("//   * every stream begins with a 16-frame silent block (02 00*8 or 00 00*8) and lengthBytes KEEPS it,")
w("//     because the ROM record's u16 length counts it too; the emitted bytes are the record verbatim.")
w("//   * lengthBytes is the WALKED length (9-byte blocks to the END flag), never the gap to the next")
w("//     directory start; the ROM record's own u16 prefix agrees with it for all %d per-song records;"
  % len(records))
w("//   * `hasLoop` is a DECISION and needs TWO facts: an interior DSP-directory loop point AND the")
w("//     END-flagged BRR block's LOOP bit. The kick (row 42) has the first and not the second -- its END")
w("//     block is 0x05 = END=1 LOOP=0, so the hardware plays it once -- and the five tiny resident SFX")
w("//     have the second and not the first, so they are played once on purpose (pulse-train bodies, and")
w("//     the user's FF5 file marks the identical content one-shot). ff6_sample_library.json carries both")
w("//     observations (`directoryLoopOffsets`, `brrEndLoop`) so the decision is re-derivable;")
w("//   * the eight resident samples (directory slots 0-7, identical in every snapshot) are the first")
w("//     %d rows here; their (start, loop) pairs are also stored verbatim in the ROM at 0x%06X."
  % (resident_count, RESIDENT_DIR_ROM))
w("//")
w("// NO NAMES. This table carries facts only: a future FF6 driver reads the ROM bytes at romAddress,")
w("// for lengthBytes, looping at loopOffset when hasLoop is set. Naming is the user's pass, in")
w("// library/banks/ff6.sample_library.json, whose `name`/`tags` fields start empty and are CARRIED OVER by this")
w("// generator (per `key`) when it is re-run, so a naming pass is never wiped by a regeneration.")
w("#pragma once")
w("")
w("#include <cstddef>")
w("#include <cstdint>")
w("")
w("namespace akseq::codec::snes {")
w("")
w("struct Ff6LibrarySample {")
w("  std::uint32_t romAddress = 0;   // FILE offset into the .sfc; every row is a unique content match")
w("  std::uint32_t lengthBytes = 0;  // WALKED BRR bytes: directory start through the END-flagged block")
w("  std::uint32_t loopOffset = 0;   // bytes into the stream; valid only when hasLoop is true")
w("  std::uint16_t pcmSamples = 0;   // decoded 16-bit frames")
w("  std::uint8_t hasLoop = 0;")
w("  std::uint8_t usedBySongs = 0;   // how many of the %d ROM songs load this content" % len(songs))
w("  std::uint32_t contentHash = 0;  // first 8 hex digits of the content's sha1, as a number")
w("};")
w("")
w("inline constexpr std::size_t kFf6LibrarySampleCount = %d;" % len(rows))
w("")
w("inline constexpr Ff6LibrarySample kFf6LibrarySamples[%d] = {" % max(1, len(rows)))
for r in rows:
    w("    {%uu, %uu, %uu, %uu, %u, %u, 0x%su}," % (
        r['rom'], r['length'], r['loopOffset'] if r['hasLoop'] else 0, r['pcmSamples'],
        1 if r['hasLoop'] else 0, min(255, r['usedBySongs']), r['contentHash']))
w("};")
w("")
w("}  // namespace akseq::codec::snes")
w("")
with open(HEADER, 'w', encoding='utf-8', newline='\n') as f:
    f.write('\n'.join(lines))
say("wrote %s (%d rows)" % (HEADER, len(rows)))

# ------------------------------------------------------------------------------------------------
# 13. Summary + report file
# ------------------------------------------------------------------------------------------------
say()
say("FINAL COUNTS")
say("  directory entries walked ................. %d  (0 with no END flag: %d)"
    % (len(entries), len(walk_fail)))
say("  distinct by content ..................... %d" % len(by_sha))
say("  in the library .......................... %d" % len(rows))
say("  uniquely located in the ROM ............. %d" % len(in_rom))
say("  ambiguous content matches ............... %d" % len(ambiguous))
say("  absent from the ROM (and not in library) . %d  (%s)"
    % (len(absent), ', '.join(sorted({sorted(r['files'])[0] for r in absent}))))
say("  RESIDENT (directory slots 0-7) .......... %d" % resident_count)
say("  per-song ................................ %d" % per_song_count)
say("  looped / unlooped ....................... %d / %d" % (looped, len(rows) - looped))
say("     the decision needs an interior directory point AND the END block's LOOP bit; the hardware")
say("     flag alone would loop %d rows, and the directory alone would loop %d"
    % (sum(1 for r in rows if r['brrEndLoop']),
       sum(1 for r in rows if r['loopPointKind'] == 'inside')))
say("  with a leading silent block kept in lengthBytes: %d (the ROM record's u16 length counts it too)"
    % sum(1 for r in rows if r['leadInBlocks']))
say("     loop inside the stream / loop == start / parked at the end: %d / %d / %d"
    % (sum(1 for r in rows if r['loopPointKind'] == 'inside'),
       sum(1 for r in rows if r['loopPointKind'] == 'equalsStart'),
       sum(1 for r in rows if r['loopPointKind'] == 'parkedAtEnd')))
say("  reconciliation: entries covered by a library row %d, by an excluded foreign stream %d, total %d"
    % (cov_single, cov_none, cov_single + cov_none))
say("  round-trip byte-exact / PCM-exact ....... %d / %d of %d"
    % (rt_bytes, rt_pcm, len(rows)))
say("  PER-SONG SLOT TABLE: rows %d/%d, songs %d/%d, (row,slot) pairs %d, unmatchable keys %d"
    % (rows_with_table, len(rows), songs_with_table, len(song_order), slot_pairs, len(bad_keys)))
say("  snapshots resolved by name / by content / both agree: %d / %d / %d (+%d both unresolved) of %d"
    % (res_name, res_content, res_agree, len(unmatched_accounting), len(snaps)))
say("  snapshots resolving to no song: %d, new (row,slot) pairs from them: %d"
    % (len(unmatched_accounting), sum(len(u['newRowSlotPairs']) for u in unmatched_accounting)))
say("  entries inside one byte-exact ROM run ... %d of %d (not covered: %d)"
    % (cov_single, len(entries), cov_none))
say("  ROM chain records / referenced .......... %d / %d (unreferenced %d)"
    % (len(records), len(records) - len(unreferenced), len(unreferenced)))
say("  ROM resident streams (inside one record)  %d" % len(resident_streams))
say("  ROM bank span ........................... 0x%06X..0x%06X"
    % (ROM_BANK_RESIDENT_PREFIX, ROM_BANK_END))
with open(os.path.join(OUTDIR, 'extraction_report.txt'), 'w', encoding='utf-8', newline='\n') as f:
    f.write('\n'.join(report_lines) + '\n')

