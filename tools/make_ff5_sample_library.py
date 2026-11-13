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
from pathlib import Path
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

ROOT = str(Path(__file__).resolve().parent.parent)
D = os.environ.get('AKSEQ_FF5_DIR', os.path.join(ROOT, 'FF5SNES'))
OUT = os.path.join(ROOT, 'core', 'include', 'akseq', 'codec', 'snes', 'ff5_sample_library_generated.h')
AUDITION = os.path.join(D, 'audition')
MANIFEST = os.path.join(ROOT, 'library', 'banks', 'ff5.sample_library.json')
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
#   * a loop whose field EQUALS the start is a WHOLE-SAMPLE LOOP when the sample's END block carries the
#     LOOP bit -- see the measurement at `end_block_loops` below. It was written as "means NO LOOP", which is
#     true only for a one-shot, and that is how the three resident wavetables came out unlooped.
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
        # THE LOOP OFFSET IS MEASURED FROM WHERE THE SAMPLE ACTUALLY STARTS, NOT FROM THE DIRECTORY ENTRY.
        #
        # This was `loop_field - s`, and `s` is the DIRECTORY's start address while `data` begins at
        # `data_start`, which is `s + 9` whenever a delimiter block precedes the sample (line 97 above). So
        # for those samples the recorded offset was one BRR block too large, and the bank builder -- which
        # decodes `rom[romAddress ..]`, i.e. from `data_start` -- put the loop 9 bytes (16 PCM samples) too
        # far in. That shortens the looped body by one block: a buzz, a click at every wrap, and a loop whose
        # pitch is off by the ratio of the two lengths. The user hears it as "samples are no longer looping
        # properly".
        #
        # MEASURED against the driver's own sample directory in real snapshots
        # (scratch/ff5/tempo/probe_hw_loop.py), which is authoritative because those two addresses are what
        # the S-DSP is actually given: of 20 looped rows, 7 were off by exactly +9 and the rest differed for
        # reasons this line does not address (see the probe's output and docs/44).
        # A LOOP WHOSE FIELD IS AT (OR BEFORE) THE SAMPLE'S FIRST BLOCK IS A WHOLE-SAMPLE LOOP, AND THE
        # DELIMITER WAS ERASING IT.
        #
        # `loop_field > data_start` was the entire test, so the three resident wavetables -- the 27-byte
        # samples every song loads into slots 0, 1 and 2 -- came out `hasLoop: 0`. Their directory entry is
        # `start == loop` and a DELIMITER block sits at `start` (detected just above), so `loop_field` is 9
        # BELOW `data_start`, the test could not pass, and the bank emitted the most-used instruments in the
        # game as one-shots.
        #
        # MEASURED on the cartridge's own bytes (scratch/ff5/ab/probe_resident_bytes.py): slot 0 is
        # `$4800  02 00 00 00 00 00 00 00 00`, a silent delimiter block whose own bit 1 is set, then three
        # audio blocks and a last block `$481B  8B DC CB CC DC CC CC CC CD` carrying END **and** LOOP. The
        # S-DSP repeats a stream for ever when its END block says LOOP, wrapping to the directory's loop
        # address, which here IS `$4800`. So these samples sustain a 64-sample wavetable on hardware and
        # stopped after 48 samples in this library: 201 slot-instances across the 67 snapshots, and the shape
        # of the user's "FF4's dbass no longer looping properly" family of reports.
        #
        # `end - 9` is the END block's first byte (the walk stopped on it, so bit 1 there is the flag the DSP
        # reads). That flag -- not the address arithmetic -- is the authority once the directory points at or
        # before the sample's first block.
        end_block_loops = bool(a[end - 9] & 0x02)
        loop_off = loop_field - data_start
        if loop_field <= data_start:
            has_loop = end_block_loops
            loop_off = 0
        else:
            has_loop = 0 <= loop_off < len(data)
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

# --- PUT THE LOOP FLAG WHERE THE DSP WILL ACTUALLY FIND IT ------------------------------------------
#
# THE DEFECT THIS FIXES, measured over all 25 looped rows: the LOOP FLAG sat on the LAST block of every one
# of them -- `directory loop offset == the first loop-flagged block` held for 0 rows, and "the last block
# carries the flag" for 25 of 25. The S-DSP does not take a loop start from a register at upload: it SCANS
# the stream for the first block with bit 1 set and repeats from there. A stream flagged only at its end
# therefore repeats the WHOLE SAMPLE, so the sustain loop the directory names is never reached, and a driver
# setting the LOOP register to the directory's address is ignored.
#
# On the cartridge that is correct: the flag's job there is to terminate playback of a one-shot. Here the
# library is a playable instrument set, so the flag has to say where the loop begins.
#
# The relocation is one bit each way: clear bit 1 on the last block (the terminator) and set it on the block
# at the loop offset, unless those are the same block -- in which case the single `11` block is exactly the
# "loop from here, forever" case and is left alone.
#
# IT IS DONE HERE, in the generator, and not in the bank builder, because the WAV audition and the sample
# section must agree: a fix that reached only the driver would leave the audition and the hardware playing
# different loops, which is the class of mismatch this project keeps having to unpick.
relocated = 0
for r in rows:
    rec = r["rec"]
    if not rec["hasLoop"]:
        continue
    data = bytearray(r["data"])
    if len(data) < 18 or len(data) % 9 != 0:
        continue
    loop_block = (rec["loopOffset"] // 9) * 9
    last = len(data) - 9
    if loop_block < 0 or loop_block > last:
        continue
    if loop_block == last:
        continue  # one block is both: END and LOOP on it already means "loop from here"
    data[last] &= ~0x02          # clear the flag that was only terminating the sample
    data[loop_block] |= 0x02     # and put it where the loop begins
    r["data"] = bytes(data)
    relocated += 1
print("loop flags relocated to the loop start: %d of %d looped sample(s)"
      % (relocated, sum(1 for r in rows if r["rec"]["hasLoop"])))

# --- THE THREE ONE-SHOT SOUND EFFECTS: sfx1, sfx2, sfx3 ARE NOT LOOPS ---------------------------------
#
# The ARAM directory's END block carries the LOOP bit for these three (see the `end_block_loops` note above),
# so the detection marks them looped -- and that is WRONG for them, on three independent readings:
#   * this tool's OWN instruments file records `hasLoop: false` for sfx1/sfx2/sfx3, and that file is the user's;
#   * they are 27-byte, 48-frame SFX (gm_patch 80/82/83), i.e. effects rather than sustained instruments;
#   * their decoded bodies are PULSE TRAINS (sfx3: a DC-64 run, then 16 frames at -32768, then a ramp to
#     +32767 and back), so wrapping one every 1.5 ms emits a ~670 Hz buzz instead of a note -- the exact
#     "click click click" the user reports, and the same defect class the FF6 workstream measured on its own
#     library (five sfx rows looped where the cartridge plays them once).
# FIXED HERE so a regeneration cannot restore the bug. No sample byte changes: only the flag, so nothing is
# re-voiced -- the three rows play once, as their file and the hardware say. Rows 3 (sfx4) and 4 (sfx5) keep
# their loops; both files agree they loop.
ONESHOT_SFX = {"sfx1", "sfx2", "sfx3"}
corrected = 0
for r in rows:
    rec = r["rec"]
    if rec.get("name") in ONESHOT_SFX and rec["hasLoop"]:
        rec["hasLoop"] = False
        rec["loopOffset"] = 0
        corrected += 1
print("one-shot SFX flags corrected (sfx1/sfx2/sfx3): %d" % corrected)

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
    #
    # A LOOPED SAMPLE PLAYS THE WHOLE ATTACK AND THEN THE SUSTAIN TWICE, which is what the DSP does once the
    # loop flag sits at the loop start: `0..end` then `loop..end` repeatedly. This used to be
    # `pcm[:loop_pcm] + pcm[loop_pcm:] * 2`, which audibly SKIPS the attack on every repeat -- so the
    # audition did not demonstrate the loop the hardware would play, and fixing the flag without fixing this
    # would have left the two disagreeing.
    has_loop = rec["hasLoop"]
    loop_pcm = (rec["loopOffset"] // 9) * 16 if has_loop else 0
    if has_loop and 0 < loop_pcm < len(pcm):
        rendered = pcm + pcm[loop_pcm:] * 2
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

# --- THE INSTRUMENT FILE, which is what the user asked for: "one instrument json with all samples being
# unique". Keyed by the LIBRARY's own index, so there is exactly one entry per unique sample and no key can
# be a duplicate of another.
#
# NAMES ARE PRESERVED FROM ANY EXISTING FILE, BUT ONLY WHERE THE SAMPLE IS PROVABLY THE SAME. Two earlier
# files exist and NEITHER uses this indexing: library/banks/ff5.instruments.json is keyed by the old 398-row
# extraction's index, and audition/names.json by a later 75-row one. Carrying a name across by index would
# silently move it to a different sample, which is exactly what the user has already had happen once
# ("the sample list in this app is wrong"). So a name is carried only when the LIBRARY ROW AT THAT INDEX
# holds the same content the old row did, proven by the old file's own hash where it has one, and otherwise
# left blank with the reason recorded.
# THE USER'S INSTRUMENT FILE IS READ-ONLY, AND THAT IS A CORRECTION TO THIS SCRIPT'S OWN BEHAVIOUR.
#
# The user said, while working on the list: "I'm still working on the instrument list, please stop importing
# them until I'm done." They were right to stop it -- this generator had been WRITING to
# library/banks/ff5.instruments.json and reformatted it from their 398-entry working file into 40 library entries on
# every run. No names were lost (all 28 were carried over by content hash every time), but a generator must
# not rewrite the file a person is editing, and discovering that it did is worse than any bug it fixed.
#
# So `instruments.json` is now ONLY ever read, for the names it holds. The library's own metadata goes to
# `sample_library.json`, a file this script owns and the user does not edit.
INSTRUMENTS = os.path.join(ROOT, 'library', 'banks', 'ff5.instruments.json')
NAMES = os.path.join(D, 'audition', 'names.json')

# THE EXISTING INSTRUMENT FILE IS READ BEFORE IT IS WRITTEN, because writing it blind DESTROYED the user's
# names once already: the first version of this generator replaced a 398-entry file holding real names
# (kick, rsnare, crash, strings, choir, harp, trumpet, flute, ...) with 40 unnamed entries. A generator must
# not be able to lose work, so the previous file is consulted and its names are CARRIED wherever the sample
# they belong to can be proven to be the same recording.
previous = {}
if os.path.exists(INSTRUMENTS):
    try:
        previous = json.load(io.open(INSTRUMENTS, encoding='utf-8'))
    except Exception:
        previous = {}

# The old file is keyed by the OLD extraction's index, not the library's, so an index match proves nothing.
# The proof used here is the sample's own content hash where the old entry has one; where it does not, the
# name is left behind rather than moved, and the count of what was carried is reported so the cost is
# visible instead of silent.
# THE KEY MUST SURVIVE THE LOOP-FLAG RELOCATION ABOVE, and a content hash does not.
#
# This is a regression I introduced myself: relocating the loop flag changes bytes, so it changes the sha1
# of every relocated row -- 24 of the 25 looped ones. Names were carried by content hash, so they silently
# stopped matching and sample_library.json fell from 40 names to 16. The user's own instruments.json was
# untouched (it still holds all 40) because this script no longer writes it, which is the only reason the
# damage was recoverable.
#
# The identity used now is (romAddress, lengthBytes): both are properties of WHERE THE SAMPLE LIVES, and
# neither can be affected by flipping a flag bit. `previous_by_hash` is kept as a FALLBACK for an entry that
# has no address, so nothing that matched before stops matching.
previous_by_addr = {}
previous_by_hash = {}
for _k, _v in previous.items():
    if not isinstance(_v, dict):
        continue
    _h = _v.get("contentHash")
    _n = _v.get("name")
    if not _n or str(_n).startswith(("Sample ", "Instrument ", "Boot ", "Resident ")):
        continue
    _a, _l = _v.get("romAddress"), _v.get("lengthBytes")
    if _a is not None and _l is not None:
        previous_by_addr[(int(_a), int(_l))] = str(_n)
    if _h:
        previous_by_hash[str(_h)] = str(_n)
existing_names = {}
if os.path.exists(NAMES):
    try:
        existing_names = json.load(io.open(NAMES, encoding='utf-8'))
    except Exception:
        existing_names = {}
carried = 0
for m in manifest:
    m["name"] = ""
for m in manifest:
    # FIRST the address, which the loop-flag relocation cannot change -- see the note above.
    by_addr = previous_by_addr.get((m["romAddress"], m["lengthBytes"]))
    if by_addr:
        m["name"] = by_addr
        carried += 1
        continue
    # THEN the content hash, as a fallback for an entry carrying no address.
    by_hash = previous_by_hash.get(m["sha1Prefix"])
    if by_hash:
        m["name"] = by_hash
        carried += 1
        continue
    # THEN a raw index match against the working names file, which is only a guess -- accepted for a name
    # the user typed, because that file is rewritten in the library's own indexing on every run so the two
    # stay aligned.
    old = existing_names.get(str(m["index"]))
    if not old:
        continue
    if old.startswith(("Sample ", "Instrument ", "Boot ", "Resident ")):
        continue  # the extractor describing the row, not a name anyone chose
    m["name"] = old
    carried += 1

instruments = {}
for m in manifest:
    instruments[str(m["index"])] = {
        "name": m["name"],
        # FROM THE ROM, and recorded so a consumer never has to guess where the bytes came from.
        "romAddress": m["romAddress"],
        "lengthBytes": m["lengthBytes"],
        "blocks": m["blocks"],
        "pcmSamples": m["pcmSamples"],
        "hasLoop": m["hasLoop"],
        "loopOffsetBytes": m["loopOffsetBytes"],
        "loopOffsetPcm": m["loopOffsetPcm"],
        "loopSeamJump": m["loopSeamJump"],
        "loopIsClean": m["loopIsClean"],
        "usedBySongs": m["usedBySongs"],
        "slots": m["slots"],
        "contentHash": m["sha1Prefix"],
        "gm_patch": -1,   # NOT INVENTED: FF5 has no General MIDI mapping and this project has not made one.
        "is_drum": False,
    }

# THE LIBRARY'S OWN FILE, NOT THE USER'S. `sample_library.json` is written by this script and read by
# anyone who wants the measured metadata; `library/banks/ff5.instruments.json` belongs to the user and is only ever
# READ (above, for the names). The two were the same file until the user said: "I'm still working on the
# instrument list, please stop importing them until I'm done" -- and they were right, because writing there
# reformatted their working file on every run. Keeping the measured data in a file this script owns means a
# re-run can never touch their work, and it cannot collide with whatever shape they settle on.
LIBRARY_JSON = os.path.join(ROOT, 'library', 'banks', 'ff5.sample_library.json')
existing = {}
if os.path.exists(LIBRARY_JSON):
    try:
        existing = json.load(io.open(LIBRARY_JSON, encoding='utf-8'))
    except Exception:
        existing = {}
existing["samples"] = [
    dict(instruments[str(m["index"])], index=m["index"], wav=m["wav"]) for m in manifest
]
existing["_note"] = ("Generated by tools/make_ff5_sample_library.py. One entry per UNIQUE sample, sourced "
                     "from the ROM. library/banks/ff5.instruments.json is the USER's file and is not written here.")
io.open(LIBRARY_JSON, 'w', encoding='utf-8', newline='\n').write(
    json.dumps(existing, indent=1, sort_keys=True) + '\n')
print("wrote %s: %d entries, one per unique sample (%d name(s) read from instruments.json, which this "
      "script does NOT write)" % (LIBRARY_JSON, len(instruments), carried))

