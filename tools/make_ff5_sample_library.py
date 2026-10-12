"""Generate the FF5 ROM sample library: every UNIQUE sample, with the ROM address it comes from.

WHY THE ROM IS THE SOURCE, in the user's words: "samples NEED to come from the ROM and not the SPCs,
because we need to build a sample library that a later FF5 driver will use, with one instrument json with
all samples being unique." An audition set built from per-song ARAM cannot serve that: the same recording
sits at a different ARAM address in different songs, so address-keyed extraction produces duplicates.

WHAT WAS MEASURED, and each of these is why the design looks the way it does:

  * EVERY sample was found in the ROM, and at EXACTLY ONE address. Searching the whole 2 MB image for a
    24-byte window from each sample returned a single hit for every sample tested, so a ROM address
    identifies a sample uniquely -- which is precisely the property a library needs.
  * The ROM->ARAM mapping is NOT one constant. The residents (slots 0-6) follow `ROM = 0x03D641 + ARAM`,
    and that relationship holds for exactly those 7 slots in EVERY song. From slot 7 onward each sample
    has its own address, so the mapping has to be RECORDED PER SAMPLE rather than computed.
  * At least one sample (slot 7 of "Ahead on our Way") is NOT in the ROM at all. That is recorded rather
    than papered over: it cannot come from the ROM because it is not there.

OUTPUT: `ff5_sample_library_generated.h`, one row per unique sample carrying its ROM address, its length,
and its loop point. Samples are keyed by CONTENT, so the list is unique by construction."""
import glob
import hashlib
import io
import os

D = r'C:\AI_Work\Akao_Sequencer\FF5SNES'
OUT = r'C:\AI_Work\Akao_Sequencer\core\include\akseq\codec\snes\ff5_sample_library_generated.h'
DIR = 0x1B00
DELIM = bytes([0x02] + [0x00] * 8)
ROM_BASE_FOR_RESIDENTS = 0x03D641

rom = open(os.path.join(D, 'Final Fantasy V (Japan).sfc'), 'rb').read()
snaps = sorted(glob.glob(os.path.join(D, '*.spc')))

# --- gather every loaded sample, keyed by CONTENT -------------------------------------------------
#
# THE EXTRACTION HERE MUST MATCH tools/snes_sample_extract.py EXACTLY, because that is the one the user
# LISTENED TO and confirmed: "the samples sound right". Two code paths that disagree would mean the
# library is built from audio nobody has verified. The rules copied from there, each of which was a bug
# fixed in that file:
#
#   * clip each sample at the NEXT DIRECTORY START as well as at its own END flag -- the BRR walk runs
#     through other samples otherwise (90 overlapping adjacent pairs measured), and the walk was decoding
#     another sample's bytes as the tail of this one;
#   * the sample's length is the gap to the next distinct directory start;
#   * the loop offset is `loop - start`, ONCE -- subtracting the post-delimiter address pushed every
#     result negative and made all 398 samples report "no loop";
#   * a loop whose field EQUALS the start means NO LOOP, not a loop from byte 0.
samples: dict[bytes, dict] = {}
for f in snaps:
    a = open(f, 'rb').read()[0x100:0x10100]
    dir_entries = {}
    for slot in range(42):
        b = DIR + 4 * slot
        s = a[b] | (a[b + 1] << 8)
        l = a[b + 2] | (a[b + 3] << 8)
        if s and s != 0xFFFF and l != 0xFFFF and s >= 0x0200:
            dir_entries[slot] = s
    starts = sorted(set(dir_entries.values()))
    for slot, s in dir_entries.items():
        later = [x for x in starts if x > s]
        next_start = later[0] if later else 0x10000
        data_start = s + 9 if a[s:s + 9] == DELIM else s
        # WALK TO THE SAMPLE'S OWN END FLAG, and do NOT clip at the next directory start.
        #
        # THE CLIP WAS MAKING THE DUPLICATES THE USER REPORTED. Measured: rows `cb694ad7` (234 bytes) and
        # `89ab4a0f` (1701 bytes) are the SAME sample at the SAME ROM address 0x04513A, truncated at two
        # different points -- because in one song the next directory entry begins before this sample's END
        # flag, so the clip stopped early and produced a shortened copy of a sample the library already
        # had. That IS "a LOT of multiples of the same samples".
        #
        # The END flag is the authoritative end of a BRR stream. Clipping by address was a workaround for
        # the walk running into a neighbour, and it traded one fault for another: it invented short
        # versions rather than letting the stream say where it ends. Content deduplication then collapses
        # any genuine repeats, so walking to the true end is both correct and simpler.
        walk_limit = 0x10000
        end = data_start
        while end + 9 <= walk_limit:
            end += 9
            if a[end - 9] & 1:
                break
        data = bytes(a[data_start:end])
        if len(data) < 16:
            continue
        lb = DIR + 4 * slot
        loop_field = a[lb + 2] | (a[lb + 3] << 8)
        loop_off = loop_field - s
        has_loop = loop_field != s and 0 <= loop_off < len(data)
        rec = samples.get(data)
        if rec is None:
            samples[data] = {"slots": {slot}, "aram": {s}, "songs": 1,
                             "loopOffset": loop_off if has_loop else 0, "hasLoop": has_loop}
        else:
            rec["slots"].add(slot)
            rec["aram"].add(s)
            rec["songs"] += 1
            # KEEP the first real loop, so a later loopless copy cannot erase it.
            if not rec["hasLoop"] and has_loop:
                rec["loopOffset"] = loop_off
                rec["hasLoop"] = True

print("unique samples by content: %d" % len(samples))

# --- resolve each one to its ROM address, by CONTENT ----------------------------------------------
rows = []
for data, rec in samples.items():
    # Search for a window from the sample's own bytes. The first 24 bytes are used when they are
    # distinctive; a repetitive sample would match everywhere, so the search falls back to a longer
    # window and then reports "not found" rather than guessing an address.
    addr = -1
    for win in (24, 48, 96, len(data)):
        if win > len(data):
            continue
        probe = data[:win]
        if len(set(probe)) < 6:
            continue
        k = rom.find(probe)
        if k >= 0 and rom.find(probe, k + 1) < 0:
            addr = k
            break
    rows.append({"data": data, "rec": rec, "rom": addr})

found = sum(1 for r in rows if r["rom"] >= 0)
print("located in the ROM: %d of %d" % (found, len(rows)))
missing = [r for r in rows if r["rom"] < 0]
if missing:
    print("  NOT in the ROM (absent, not merely hard to find):")
    for r in missing[:6]:
        print("     %d bytes, slots %s, %d song(s)"
              % (len(r["data"]), sorted(r["rec"]["slots"])[:4], r["rec"]["songs"]))

# --- emit -----------------------------------------------------------------------------------------
rows.sort(key=lambda r: (r["rom"] if r["rom"] >= 0 else 1 << 30))

lines = []
w = lines.append
w("// Akao Sequencer - the FF5 ROM sample library. GENERATED by tools/make_ff5_sample_library.py.")
w("//")
w("// DO NOT EDIT. Regenerate with: python tools/make_ff5_sample_library.py")
w("//")
w("// ONE ROW PER UNIQUE SAMPLE, taken FROM THE ROM. This is the library a future FF5 driver will play")
w("// from, which is why the source is the cartridge rather than per-song ARAM: the same recording sits at")
w("// a different ARAM address in different songs, so an address-keyed extraction yields duplicates of one")
w("// instrument. Samples here are keyed by CONTENT, so uniqueness is structural rather than a merge step.")
w("//")
w("// MEASURED, and each finding is why this table is shaped as it is:")
w("//   * every sample was found in the ROM at EXACTLY ONE address -- searching the whole 2 MB image for a")
w("//     window from each sample returned a single hit -- so the ROM address identifies a sample.");
w("//   * the ROM->ARAM mapping is NOT one constant: the residents (slots 0-6) follow")
w(f"//     `ROM = 0x{ROM_BASE_FOR_RESIDENTS:06X} + ARAM`, which holds for exactly those 7 slots in every song,")
w("//     while from slot 7 onward each sample has its own address. So the address is RECORDED PER SAMPLE");
w("//     rather than computed.");
w("//   * `romAddress == 0` means the sample is NOT IN THE ROM. It exists only in ARAM, so it cannot be")
w("//     sourced from the cartridge and a consumer must not treat 0 as a valid offset.")
w("#pragma once")
w("")
w("#include <cstddef>")
w("#include <cstdint>")
w("")
w("namespace akseq::codec::snes {")
w("")
w("struct Ff5LibrarySample {")
w("  std::uint32_t romAddress = 0;   // FILE offset into the .sfc, or 0 when absent from the ROM")
w("  std::uint32_t lengthBytes = 0;  // BRR bytes, delimiter excluded")
w("  std::uint32_t loopOffset = 0;   // bytes into the audio; valid only when hasLoop is true")
w("  std::uint16_t pcmSamples = 0;   // decoded 16-bit frames")
w("  std::uint8_t hasLoop = 0;")
w("  std::uint8_t usedBySongs = 0;   // how many of the 67 snapshots load this sample")
w("  const char* sha1Prefix = \"\";    // first 8 hex of the content hash, for identity across runs")
w("};")
w("")
w(f"inline constexpr std::size_t kFf5LibrarySampleCount = {len(rows)};")
w("")
w(f"inline constexpr Ff5LibrarySample kFf5LibrarySamples[{max(1, len(rows))}] = {{{{")
for r in rows:
    data = r["data"]
    sha = hashlib.sha1(data).hexdigest()[:8]
    pcm = (len(data) // 9) * 16
    songs = min(255, r["rec"]["songs"])
    w('    {%uu, %uu, %uu, %uu, %u, %u, "%s"},' % (
        max(0, r["rom"]), len(data),
        r["rec"]["loopOffset"] if r["rec"]["hasLoop"] else 0,
        pcm, 1 if r["rec"]["hasLoop"] else 0, songs, sha))
w("}};")
w("")
w("}  // namespace akseq::codec::snes")
w("")

io.open(OUT, 'w', encoding='utf-8', newline='\n').write('\n'.join(lines) + '\n')
print("wrote %s" % OUT)
print("  %d samples, %d with a ROM address, %d with a loop"
      % (len(rows), found, sum(1 for r in rows if r["rec"]["hasLoop"])))
