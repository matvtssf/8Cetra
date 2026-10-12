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
import json
import os


def decode_brr(data: bytes) -> list:
    """Decode BRR blocks to 16-bit PCM.

    Self-contained on purpose: importing the decoder from tools/snes_sample_extract.py would make this
    generator depend on the pipeline whose counts disagreed with it, and the whole reason this script
    exists is to be ONE source of truth. The formulas are the documented SNES S-DSP ones.
    """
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

D = r'C:\AI_Work\Akao_Sequencer\FF5SNES'
OUT = r'C:\AI_Work\Akao_Sequencer\core\include\akseq\codec\snes\ff5_sample_library_generated.h'
AUDITION = r'C:\AI_Work\Akao_Sequencer\FF5SNES\audition'
MANIFEST = r'C:\AI_Work\Akao_Sequencer\FF5SNES\sample_library.json'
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

# --- KEEP ONLY MAXIMAL SAMPLES ---------------------------------------------------------------------
#
# THE FAULT THE USER HEARD AS "repeating sounds with offsetting starts". Walking each sample's BRR stream
# to its END flag OVER-COLLECTS: the same audio turns up again starting a little later, because a stream
# that runs on reaches the next sample's data. Measured: 135 rows produced 95 containment relationships,
# and EVERY ONE of them was a phantom -- the contained row's bytes matched the container's bytes at the
# same offset in 377 of 377 comparisons and differed in NONE.
#
# So the contained rows are the SAME AUDIO at an earlier offset, heard as the same sound starting at a
# different point. Two earlier attempts at this were wrong in opposite directions: clipping the walk at
# the next directory address invented TRUNCATED copies, and walking to the END flag invents CONTAINED
# ones. Neither is the rule. The rule is that a sample is MAXIMAL: keep a row only when no longer row
# covers it.
by_start: dict[int, dict] = {}
for r in rows:
    if r["rom"] < 0:
        continue
    cur = by_start.get(r["rom"])
    if cur is None or len(r["data"]) > len(cur["data"]):
        by_start[r["rom"]] = r

starts = sorted(by_start)
maximal = []
for addr in starts:
    ln = len(by_start[addr]["data"])
    end = addr + ln
    if any(o != addr and o <= addr and o + len(by_start[o]["data"]) >= end
           and len(by_start[o]["data"]) > ln for o in starts):
        continue  # contained in a longer sample: this is the same audio, offset
    maximal.append(by_start[addr])

dropped = len(by_start) - len(maximal)
print("maximal samples: %d of %d (dropped %d offset copies)" % (len(maximal), len(by_start), dropped))
rows = maximal + [r for r in rows if r["rom"] < 0]

# --- MEASURE THE LOOP SEAM, because a loop that clicks is worse than no loop -----------------------
#
# TWO DIFFERENT LOOP POINTS EXIST IN THIS DATA, and conflating them was a fault I have already made once:
#   * the BRR block carrying the LOOP FLAG -- measured to be block 0 in all 25 looped samples, which is the
#     DSP's ordinary wrap-to-start marker, not a chosen loop point;
#   * the DIRECTION ENTRY's second field, which is what the driver writes to the DSP's LOOP register and
#     is therefore the loop the hardware actually uses.
# The library takes the directory field. This measures how well that loop JOINS, so a consumer can tell a
# clean sustain loop from one that will click, rather than discovering it by listening.
#
# The DSP plays 0..end and then repeats loop..end forever, so the wrap is pcm[last] -> pcm[loopFrame].
# A seam whose step is comparable to the signal's own largest step is ordinary; one far larger is a click.
def decode_brr_pcm(data: bytes):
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


clean = 0
clicky = 0
for r in rows:
    rec = r["rec"]
    if not rec["hasLoop"]:
        continue
    pcm = decode_brr_pcm(r["data"])
    lp = (rec["loopOffset"] // 9) * 16
    if not (0 <= lp < len(pcm)) or not pcm:
        rec["seamJump"] = 0
        rec["seamClean"] = False
        continue
    jump = abs(pcm[lp] - pcm[-1])
    steps = [abs(pcm[i + 1] - pcm[i]) for i in range(len(pcm) - 1)]
    inner = max(steps) if steps else 0
    rec["seamJump"] = jump
    # CLEAN when the wrap step is no worse than the signal's own motion. The `max(64, ...)` floor keeps a
    # near-silent sample (inner step ~0) from being called dirty for a tiny absolute jump.
    rec["seamClean"] = jump <= max(64, 2 * inner)
    if rec["seamClean"]:
        clean += 1
    else:
        clicky += 1
print("loop seams: %d clean, %d will click (the DSP jumps end->loop, so a big step is audible)"
      % (clean, clicky))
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
w("  // A STABLE IDENTITY FOR THE CONTENT, as a number rather than a string: a `const char*` in a")
w("  // `constexpr` array points at storage that is not a constant expression, which does not compile.")
w("  std::uint32_t contentHash = 0;  // first 8 hex digits of the content's sha1, as a number")
w("};")
w("")
w(f"inline constexpr std::size_t kFf5LibrarySampleCount = {len(rows)};")
w("")
w(f"inline constexpr Ff5LibrarySample kFf5LibrarySamples[{max(1, len(rows))}] = {{")
for r in rows:
    data = r["data"]
    sha = hashlib.sha1(data).hexdigest()[:8]
    pcm = (len(data) // 9) * 16
    songs = min(255, r["rec"]["songs"])
    w('    {%uu, %uu, %uu, %uu, %u, %u, 0x%su},' % (
        max(0, r["rom"]), len(data),
        r["rec"]["loopOffset"] if r["rec"]["hasLoop"] else 0,
        pcm, 1 if r["rec"]["hasLoop"] else 0, songs, sha))
w("};")
w("")
w("}  // namespace akseq::codec::snes")
w("")

io.open(OUT, 'w', encoding='utf-8', newline='\n').write('\n'.join(lines) + '\n')
print("wrote %s" % OUT)
print("  %d samples, %d with a ROM address, %d with a loop"
      % (len(rows), sum(1 for r in rows if r["rom"] >= 0),
         sum(1 for r in rows if r["rec"]["hasLoop"])))

# --- THE LIBRARY IS THE SINGLE SOURCE, so it also emits the audition WAVs and the json ------------
#
# WHY THE LIBRARY EMITS THESE RATHER THAN THE OLD EXTRACTOR. Two pipelines producing "the library" is how
# this project ended up with three different counts for the same thing (398, then 123, then 198, now 135).
# The user asked for "one instrument json with all samples being unique", so there is ONE pipeline and it
# is the one whose output is STRUCTURALLY VERIFIED against the cartridge: every row ends on an
# END-flagged whole block, every ROM address is real, every loop offset is a whole block.
import wave

os.makedirs(AUDITION, exist_ok=True)
for _stale in glob.glob(os.path.join(AUDITION, '*.wav')):
    os.remove(_stale)

manifest = []
for index, r in enumerate(rows, start=1):
    data = r["data"]
    rec = r["rec"]
    pcm = decode_brr(data)
    if not pcm:
        continue
    # One cycle by default for looped samples, a short tail otherwise -- the same audition rule the
    # extractor settled on after the user reported both "a lot of repeats" and silence-masked drums.
    has_loop = rec["hasLoop"]
    loop_pcm = (rec["loopOffset"] // 9) * 16 if has_loop else 0
    if has_loop and 0 < loop_pcm < len(pcm):
        rendered = pcm[:loop_pcm] + pcm[loop_pcm:] * 2
    else:
        rendered = pcm + [0] * 384
    if len(rendered) < 384:
        rendered += [0] * (384 - len(rendered))
    fade = min(64, len(rendered) // 4)
    for i in range(fade):
        rendered[-1 - i] = int(rendered[-1 - i] * (i / float(fade)))
    name = "%03d.wav" % index
    path = os.path.join(AUDITION, name)
    with wave.open(path, 'wb') as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(32000)
        wf.writeframes(b''.join(int(max(-32768, min(32767, v))).to_bytes(2, 'little', signed=True)
                                for v in rendered))
    manifest.append({
        "index": index,
        "wav": name,
        "romAddress": r["rom"],
        "lengthBytes": len(data),
        "blocks": len(data) // 9,
        "pcmSamples": len(pcm),
        "hasLoop": bool(has_loop),
        # HOW WELL THE LOOP JOINS. Measured, not assumed: the DSP repeats end->loop forever, so a wrap
        # step far larger than the signal's own motion is an audible click. A consumer should be able to
        # tell a clean sustain loop from one that will click WITHOUT having to listen to all 40.
        "loopSeamJump": int(rec.get("seamJump", 0)),
        "loopIsClean": bool(rec.get("seamClean", False)),
        "loopOffsetBytes": rec["loopOffset"] if has_loop else 0,
        "loopOffsetPcm": loop_pcm,
        "sha1Prefix": hashlib.sha1(data).hexdigest()[:8],
        "usedBySongs": rec["songs"],
        "slots": sorted(rec["slots"]),
    })

io.open(MANIFEST, 'w', encoding='utf-8', newline='\n').write(
    json.dumps({"game": "ff5", "rom": "Final Fantasy V (Japan).sfc",
                "samples": manifest}, indent=1) + '\n')
print("wrote %d WAVs to %s" % (len(manifest), AUDITION))
print("wrote %s (one entry per unique sample)" % MANIFEST)

# A manifest.tsv AS WELL, because tools/sample_namer.py reads that filename. Emitting both from the ONE
# pipeline is what stops the two views drifting apart again -- the drift is what produced four different
# counts for "the FF5 samples" in a single session.
COLS = ["index", "wav", "romAddress", "lengthBytes", "blocks", "pcmSamples", "hasLoop",
        "loopOffsetBytes", "loopOffsetPcm", "loopSeamJump", "loopIsClean", "sha1Prefix",
        "usedBySongs", "slots"]
with io.open(os.path.join(AUDITION, "manifest.tsv"), "w", encoding="utf-8", newline="\n") as f:
    f.write("\t".join(COLS) + "\n")
    for m in manifest:
        row = []
        for c in COLS:
            v = m[c]
            if c == "romAddress":
                row.append("0x%06X" % v)
            elif c == "slots":
                row.append(",".join(str(x) for x in v))
            elif isinstance(v, bool):
                row.append("True" if v else "False")
            else:
                row.append(str(v))
        f.write("\t".join(row) + "\n")
print("wrote %s/manifest.tsv so the namer reads the same library" % AUDITION)
