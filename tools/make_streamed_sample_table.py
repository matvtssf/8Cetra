#!/usr/bin/env python3
"""make_streamed_sample_table.py - bake the Mesen capture of driver-rewritten sample payloads into
`core/include/akseq/codec/snes/streamed_samples_generated.h`.

WHY THIS TABLE EXISTS
    The user's ruling for the noise instrument is the PWM trade, verbatim: "we do it like we did the
    pulse width modulation. It only PLAYS in our player, and plays in the driver because the driver does
    it in real time, but then when it converts to Playstation we use the sample, fair trade?" Implementing
    that trade needs the measured answer to one question, per song: does the game's SPC700 driver rewrite
    a DIR-listed sample payload while a voice plays it, or is the sample static? This generator is the
    only place that answer becomes code. It reads the capture evidence written by
    `tools/capture_streamed_sample.py` (`scratch/stream/INDEX.json` plus the per-fixture survey/focus
    JSON) AND the `.spc` fixtures themselves, cross-checks the two, and emits one constexpr table.

WHAT IS CHECKED, NOT ASSUMED (each failure is a hard error with the count that disagreed)
    * exactly the EXPECTED fixtures are present, with the expected ID666 title, game and whole-file
      sha256;
    * every played slot's DIR start/loop/payload length and payload sha256 are recomputed from the
      `.spc` FILE and must equal the capture's `spc_payload_sha256` -- the join the C++ bank builder uses
      is therefore proven on both sides here;
    * every played slot's verdict is `static` and `decisive_animated_played_slots` is empty. This is the
      measured result for all 12 fixtures (docs/94 6D4). If a future capture finds a player slot whose
      payload streams, that is REAL new information and the generator REFUSES to bake silently: the C++
      consumer and the Player animator have to be wired for it first;
    * the one genuinely animated DIR payload the corpus has (Chrono Trigger's resident PWM pulse, slot 16
      at ARAM $1DC2->$1DCB) is checked frame for frame from the focus capture: 5 BRR blocks, loop at
      byte 9, write rate, distinct states, and the state that equals the snapshot's own payload (the
      static representative the export trade names);
    * the capture windows are large enough to claim "static" for: a per-frame rewrite would show at every
      survey sample, so the verdict does not depend on sampling density, but a window of a few frames
      could miss a one-off rewrite. The minimums are stated and checked.

THE GENERATED TABLE'S THREE PARTS
    kStreamedSampleCaptures[]     one row per captured fixture (what was watched, for how long, verdicts)
    kStreamedSamplePlayedRows[]   one row per PLAYED slot: slot, DIR start/loop, payload sha256, verdict
    kStreamedSampleAnimatedRows[] DIR payloads that genuinely change, with their captured states as BRR
                                  bytes; `kind` says whether AkaoBank::PwmPulse already models it (the CT
                                  resident pulse) or a sample row the generic StreamedSample animator
                                  must carry (none in this corpus, and the generator refuses to pretend)

USAGE
    python tools/make_streamed_sample_table.py                 write the header
    python tools/make_streamed_sample_table.py --report        print the same checks + a summary, no write
    python tools/make_streamed_sample_table.py --check         verify the checked-in header matches what
                                                               the evidence would produce (no write)

The capture evidence is not in the repository (the fixtures are gitignored); the header carries the
fixture sha256 of every input, so what produced it is readable without them. After changing this file:
    python tools/make_streamed_sample_table.py
    python tools/check_generated_provenance.py --write
and commit the generator and the header together (tools/check_generated_provenance.py's MAPPING).
"""

import argparse
import hashlib
import json
import os
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STREAM_DIR = os.path.join(REPO, "scratch", "stream")
INDEX = os.path.join(STREAM_DIR, "INDEX.json")
OUT = os.path.join(REPO, "core", "include", "akseq", "codec", "snes", "streamed_samples_generated.h")

SPC_SIGNATURE = b"SNES-SPC700 Sound File Data v0.30"

# The fixtures this table is built from, in output order. The first four are the round's named test set
# (FF6-S03 = "Strong Wind", FF6-205 = "Slam Shuffle", FF5 "Musica Machina", CT "999 Voice of Lavos"); the
# eight after them are the CT/FF6 ambient sound-effect rips, captured because a streamed noise payload is
# most plausible there. `played` is the exact set of DIR slots a SOUNDING voice selected, measured by the
# capture -- checked, not trusted, so a capture that suddenly watches different slots fails loudly.
EXPECTED = [
    # slug, fixture (repo-relative, forward slashes), ID666 title, game id, played slots, min frames
    ("ff6_s03", "FF6SNES/ff6-s03.spc", "Strong Wind", "ff6", [3, 4], 600),
    ("ff6_205", "FF6SNES/ff6-205.spc", "Slam Shuffle", "ff6", [1, 2, 3, 4, 5, 6, 7], 3000),
    ("127_Musica_Machina", "FF5SNES/127 Musica Machina.spc", "Musica Machina", "ff5",
     [0, 3, 4, 6, 32, 33, 34, 35], 3000),
    ("999_Voice_of_Lavos", "CTSNES/999 Voice of Lavos.spc", "Voice of Lavos", "ct", [1, 4, 6, 32, 33], 600),
    ("999_Blackbird_Outside", "CTSNES/999 Blackbird (Outside).spc", "Blackbird (Outside)", "ct", [4, 8], 600),
    ("999_Earthquake", "CTSNES/999 Earthquake.spc", "Earthquake", "ct", [1, 4, 6], 600),
    ("999_Rain_and_Flowing_Water", "CTSNES/999 Rain and Flowing Water.spc", "Rain and Flowing Water",
     "ct", [7], 600),
    ("999_Tsunami", "CTSNES/999 Tsunami.spc", "Tsunami", "ct", [4, 7, 8], 600),
    ("999_Fall_of_Zeal", "CTSNES/999 Fall of Zeal.spc", "Fall of Zeal", "ct", [2, 4, 7], 600),
    ("999_Ocean_Waves", "CTSNES/999 Ocean Waves.spc", "Ocean Waves", "ct", [0, 7], 600),
    ("999_Time_Vortex", "CTSNES/999 Time Vortex.spc", "Time Vortex", "ct", [3, 8, 32, 33], 600),
    ("999_Rumbling", "FF6SNES/999 Rumbling.spc", "Rumbling", "ff6", [4, 7], 600),
]
# The focus capture of the one genuinely streamed payload in the corpus (CT's resident PWM pulse). Its
# numbers are checked against the focus JSON; the header's frames come from this run.
PWM_FOCUS_SLUG = "999_Voice_of_Lavos"
PWM_SLOT = 16
# The driver's write cadence is "once per emulated frame" (60.0988 Hz). Two focus runs of the same window
# measured 59.05 Hz and 53.87 Hz because the host sample interval is 1.018 / 1.116 emulated frames (the
# emulator free-runs and the MCP cannot read on every frame of every run); what is stable is the MEDIAN
# interval of 1 frame and a one-frame majority in the histogram. Both are checked, so the acceptance does
# not depend on which run happened to be lucky.
PWM_MIN_RATE_HZ = 40.0
PWM_MAX_RATE_HZ = 70.0
PWM_MAX_MEAN_INTERVAL = 1.25
PWM_MIN_ONE_FRAME_FRACTION = 0.9
MIN_SAMPLES = 100
MIN_EMULATED_SECONDS = 9.0

# ---------------------------------------------------------------------------------------------------
# THE STREAMED NOISE INSTRUMENT -- the user's correction, and the ONE thing a snapshot cannot show.
#
# The user, after the first report of this table: "you still have not gotten that streaming noise to
# work. And when I say 'Streaming noise' I do not mean water, I mean a noise sample that is streaming its
# contents through ARAM." The capture above measures .spc PLAYBACK (SPC700 only) and finds the resident
# sample static -- but the streaming the user hears is upstream of the snapshot: the game's CPU feeds new
# contents into the APU's ARAM, which an .spc file cannot carry and an SPC-only emulator cannot reproduce.
# The sample the user calls "79 sample sound" is AKAO's resident SFX noise sample: 45 BRR bytes = 5 blocks =
# 80 samples, loop at byte 27 (block 3), and the SAME payload bytes (sha256 below) in every AKAO V3/V4
# driver's resident bank -- measured in FF6 "Strong Wind" (slot 4, the PMON noise modulator), FF5 "Musica
# Machina" (slot 4) and CT "999 Voice of Lavos" (slot 4, the voice the user called channel 5).
#
# THE FAIR TRADE BY TARGET, implemented from here (the user's 2026-10-22 follow-up: the imported backup
# noise "wouldn't affect our ARAM count because our output wouldn't encode it as a noise sample on SNES
# drivers like FF5/6/CT since it's a driver feature. On PS1 and PS2 though it should be used as a sample
# that eats the aram budget. And the long loop point needs to be found if used as a sample."):
#   * the PLAYER STREAMS the sample's contents in real time (the driver side of the trade, done by us
#     because our player has no SNES CPU);
#   * an SNES-target export is a DRIVER FEATURE: the driver streams the contents and keeps the S-DSP noise
#     clock for SFX, so NO sample is added and the ARAM budget is NOT charged;
#   * a PS1/PS2 export has no driver-side streaming, so its bank carries a REAL sample -- this recording,
#     looped at the measured long loop point below -- and it IS charged to the ARAM budget.
# The stream's contents cannot be captured from a snapshot, so their CHARACTER is taken from the user's own
# reference audio (`wave/noise2.wav`: 0.94 s, 44.1 kHz mono aperiodic noise) -- that is the character the
# instrument must have, and the reference's sha256 is recorded here so the anchor is not a claim but a file
# identity. Every frame is cut from that recording at a deterministic offset, so the stream does not repeat
# in capture order and the bank build is reproducible. THE PCM IS EMITTED AS SIGNED SAMPLES, one array
# element per sample: an earlier revision emitted the WAV's bytes as elements (peak 255/32767, rms 152.9,
# an ~87x gain), which is the defect the 2026-10-23 fix removes; the loop constants are measured on the
# real samples, so the exported PS1/PS2 sample is the user's actual recording.
NOISE_INSTRUMENT_SHA256 = "88e538cc12c650ed0e1f64f0a820d5a7983019337c9587962661bf704b89215d"
NOISE_INSTRUMENT_BYTES = 45           # 5 BRR blocks = 80 samples
NOISE_INSTRUMENT_LOOP_BYTES = 27      # the directory's loop minus start (block 3)
NOISE_INSTRUMENT_MIN_ROWS = 3         # at least FF6-S03, FF5 Musica Machina and CT 999 must carry it
REFERENCE_WAV = os.path.join("wave", "noise2.wav")
REFERENCE_SHA256 = "3a4c26292c0432a239f650a599d2e1c3e11ddfaf9dc3eff2255c0158af37c1ce"
REFERENCE_RATE_HZ = 44100.0
STREAM_UPDATE_HZ = 60.0988            # the driver's own rewrite cadence (one write per emulated frame)
STREAM_FRAME_COUNT = 64               # deterministic cuts from the reference; changed only with the C++ side

# ---------------------------------------------------------------------------------------------------
# THE LONG LOOP POINT OF THE REFERENCE (the user, 2026-10-22: "there are also ARAM-updating streamed
# samples being used and the wav file in our workspace can be used to play the backup 'noise' sound ...
# On PS1 and PS2 though it should be used as a sample that eats the aram budget. And the long loop point
# needs to be found if used as a sample.")
#
# WHAT "THE LONG LOOP POINT" MEANS HERE. The reference is 0.94 s of APERIODIC noise (its top
# autocorrelation is 0.08 at lag 7429 and 0.01 % of samples repeat at any candidate lag, so there is no
# period to find -- a period detector would be measuring noise). What a listener hears at a loop seam in
# noise is therefore the WRAP STEP (a click), not a content mismatch: the exported sample is the whole
# recording and the loop point is where it jumps back, so the seam is measured as
#   seamStepRatio = |x[start] - x[end-1]| / median(|adjacent steps|)
# which is the project's own loop-seam rule in docs/94 section 6E (a ratio >= 4 is a click; the earlier
# round used the same ratio form, |wrap step| / median |step|). The measured answer: the recording loops
# onto ITSELF cleanly -- seamStepRatio 0.662 of the median step, well under the 2.0 "clean" bar and under
# half the 4.0 click threshold -- so the LONGEST possible loop is also clean: loop start sample 0, loop
# end sample 41552 (the file's 41555 samples trimmed 3 to the 28-sample SPU-ADPCM block grid, because a
# loop end must be a whole block), 1484 blocks = 23744 bytes of PS1/PS2 SPU-ADPCM. Moving the loop start
# forward makes the seam worse, not better: starts 28/56/84/112 measure 4.81/8.50/12.33/4.27 x median,
# i.e. CLICKS. So the found point is the unique longest clean loop, which is what the table bakes below.
#
# These are hard-checked against the PCM measured from wave/noise2.wav on every run: if the recording is
# replaced, or a later edit changes these values without a new measurement, the generator FAILS.
LONG_LOOP_GRID = 28                   # PSX/SPU2 SPU-ADPCM block = 28 samples (16 bytes)
LONG_LOOP_CLEAN_LIMIT = 2.0           # a seam step <= 2x the median adjacent step is not a click
LONG_LOOP_CLICK_RULE = 4.0            # docs/94 6E: |wrap step| / median |step| >= 4 is a click
LONG_LOOP_START_SAMPLE = 0            # the loop jumps back to the recording's first sample
LONG_LOOP_END_SAMPLE = 41552          # 1484 whole 28-sample blocks; the file's 41555 samples less 3
LONG_LOOP_LENGTH_SAMPLES = 41552      # end - start
LONG_LOOP_TRIMMED_SAMPLES = 3         # file samples past the last whole block (not representable)
LONG_LOOP_BLOCKS = 1484               # 41552 / 28
LONG_LOOP_SAMPLE_BYTES = 23744        # 1484 x 16: the bytes this sample charges to the ARAM budget
LONG_LOOP_SEAM_STEP = 1099.0          # |x[0] - x[41551]| in int16 units
LONG_LOOP_SEAM_MEDIAN_RATIO = 0.6620  # / median(|adjacent steps|) = 1660.0
LONG_LOOP_SEAM_RMS_RATIO = 0.537      # / rms(|adjacent steps|) = 2047.338
# The next-longest candidates (the loop start moved forward one/two/three/four blocks, same end) are
# CLICKS by the rule above. Baked so a replaced recording cannot silently change the argument.
LONG_LOOP_WORSE_STARTS = (1, 2, 3, 4)   # block indices: samples 28, 56, 84, 112
LONG_LOOP_WORSE_MIN_RATIO = 4.0

# ---------------------------------------------------------------------------------------------------
# THE ZONE SAMPLES (docs/172 section 6, the multi-zone streamed-noise instrument; re-sampled
# 2026-11-11 after the user's tone report killed the renderer-take builds).
#
# WHY THE SOURCE CHANGED. The previous takes were renders of OUR OWN PLAYER playing the snapshot's
# 80-byte directory payload -- the user's ruling, verbatim: "If you sampled it off of 8cetra, that
# would -not work-. ... If you CAPTURE IT WITH chipsynth SFC or C700's VSTs, IT IS A TONE. You are
# capturing the TONE. WE NEED THE NOISE STREAM." The real instrument is a ~2007-sample streamed
# loop the driver cycles -- never the 80 bytes the directory names. So the source is now the
# ORACLE RENDER of the user's own fixture, through spcplay (SNESAPU), never through our player:
#
#   spc_oracle_mcp spc_render  (spcplay.exe -wav -f -q -o <wav> -s 3 <spc>)
#   fixture: scratch/ff5_stream/for_user/ff5noise_ONE_NOTE_no_fade.spc
#            (DeepSeek's MCP edit of the user's isolation: ONE held noise note, key 73, program 4,
#             delayed 4 measures so the driver's stream is running; capture: 8.5 s of silence,
#             then the noise at rms ~2257 through the end of a 28.8 s render)
#
# THE CYCLE IS MEASURED. The steady region repeats with a period that is SAMPLE-STABLE across
# 15 seconds: 2006.869 samples (62.715 ms, r = 0.888, harmonics at 125.4/188.1 ms) -- the driver's
# loop cycle, roughly 25x the 80-byte directory payload. The seam search finds the phase where the
# cycle repeats EXACTLY (seam step 0) and cuts ONE CYCLE, the user's "loop it properly (one cycle)".
#
# THE THREE ZONES, AND THE TUNING. One capture, three pitches: each zone's take is the cycle
# transposed to its zone anchor (33 / 54 / 73) by PERIODIC resampling -- the read index wraps the
# cycle, so the loop seam is the cycle's own continuation at every length, and the grid trim
# (whole 28-sample blocks) is folded into the same read, which tunes the take exactly: a down
# transpose STRETCHES the loop (why the low take needs only 2 cycles for the same 1.27 s loop
# period: 2 x 10.08 x 62.7 ms), an up transpose shortens it. Envelope centroids
# 508 / 1632 / 4572 Hz; seam steps 1.3-1.6x the median adjacent step (the signal's own movement,
# far under the docs/94 6E click rule of 4); each take's loop period is its ZONE_BASE_CYCLES x
# 62.715 ms x its anchor stretch (1.268 / 1.504 / 2.007 s after the WP-F doubling), and the three
# appended runs total 120,352 bytes of SPU-ADPCM.
#
# THE PITCH LAW is unchanged from the previous build: the render row's undoed unity is 71 (the
# fixture's own `$0000` word), the capture was made at the fixture's key 73, so a target row whose
# undoed unity is V plays zone k at unity `V + renderKey[k] - 71` -- key K sounds exactly like the
# fixture sounded at key K. Zone BOUNDARIES stay 44/45 and 64/65.
ZONE_RENDER_KEYS = (33, 54, 73)
ZONE_RENDER_ROW_UNITY = 71            # the render row's undoed unity (`$0000` -> 71; see above)
ZONE_WAV = os.path.join("wave", "noise_capture_ch3.wav")   # the raw oracle capture, sha-pinned
ZONE_SHA256 = "e0827cf6a76d6a948655259a29d8d092b799fe602595b3dc6d2902bb8bec9149"
ZONE_RATE_HZ = 32000.0
ZONE_NOISE_ONSET_S = 8.0              # the fixture's 4-measure lead-in ends ~8.5 s in
ZONE_STEADY_WINDOW_S = (10.0, 13.0)   # the steady region the cycle is cut from
ZONE_CYCLE_PERIOD_SAMPLES = 2006.869  # the measured loop cycle; re-measured every run
ZONE_CYCLE_SEARCH_OFFSET = 320000     # frame where the seam search starts (the 10 s mark)
ZONE_CYCLE_T0 = 7407                  # the seam-exact cut point inside the search region
ZONE_GRID = 28                        # PSX/SPU2 SPU-ADPCM block = 28 samples (16 bytes)
# CYCLES PER ZONE TAKE. The stream EVOLVES: consecutive cycles of the capture correlate at
# r ~ 0.907 (measured over six pairs) -- the live texture drifts ~9 % every 62.7 ms, and a
# ONE-cycle loop freezes that drift, which the user heard as a bandpass-like coloration
# ("sounds like there's a bandpass or something"). Looping whole consecutive cycles keeps every
# boundary seam-exact (the period is sample-stable) while letting the texture wander.
#
# DOUBLED BY docs/175 WP-F, OPTION (a) (2026-11-11). The WP-F A/B measured the streamed-noise
# row's repetition period at exactly the take loop (the zone takes are 1.004 / 0.752 / 0.632 s at
# their anchors), so every take's cycle count is doubled: 32 / 8 / 2. That moves the loop period to
# 2.008 s / 1.504 s / 1.265 s at the anchors and, for the low zone, replaces a FROZEN one-cycle
# texture (the bandpass/whine coloration) with two consecutive cycles. Cost: the three appended
# runs grow from 60,176 to 120,352 bytes of SPU-ADPCM (still small against the PS1 512 KiB budget).
ZONE_BASE_CYCLES = (2, 8, 32)         # low key 33 / mid key 54 / base key 73

# How many rows of each kind the table is expected to carry. Kind 1 (a captured streamed SAMPLE payload) is
# zero in this corpus; the noise instrument above is not a CAPTURED stream (a snapshot cannot carry one), so
# it has its own table and count.
EXPECTED_STREAMED_SAMPLE_ROWS = 0


class Failure(Exception):
    pass


def fail(message):
    raise Failure(message)


def measure_long_loop(pcm):
    """Measure + hard-check the long loop point of the reference recording (see the constants' block).

    Returns the dict the header is rendered from. Every number here is an ASSERTION: a replaced
    recording, or an edit that moves the loop point without a new measurement, fails this function.
    """
    import numpy as np
    samples = np.asarray(pcm, dtype=np.float64)
    n = len(samples)
    steps = np.abs(np.diff(samples))
    median_step = float(np.median(steps))
    rms_step = float(np.sqrt(np.mean(steps * steps)))
    if median_step <= 0.0:
        fail("the reference recording has no sample-to-sample movement, so it has no seam to measure")

    # 1. THE GRID TRIM. A loop end is a whole 28-sample SPU-ADPCM block, so the file's tail past the
    # last whole block cannot be part of the loop.
    grid_end = (n // LONG_LOOP_GRID) * LONG_LOOP_GRID
    trimmed = n - grid_end
    if trimmed != LONG_LOOP_TRIMMED_SAMPLES:
        fail("%s is %d sample(s), which trims %d to the 28-sample grid; the table was measured with %d"
             % (REFERENCE_WAV, n, trimmed, LONG_LOOP_TRIMMED_SAMPLES))
    if grid_end != LONG_LOOP_END_SAMPLE:
        fail("%s's grid end is sample %d, not the measured %d" % (REFERENCE_WAV, grid_end,
                                                                  LONG_LOOP_END_SAMPLE))

    # 2. THE WHOLE-FILE LOOP: the longest representable loop, measured at its seam.
    start = LONG_LOOP_START_SAMPLE
    length = grid_end - start
    seam_step = abs(float(samples[start]) - float(samples[start + length - 1]))
    ratio_median = seam_step / median_step
    ratio_rms = seam_step / rms_step
    if abs(seam_step - LONG_LOOP_SEAM_STEP) > 0.5:
        fail("the loop seam step is %.1f, the table records %.1f (has %s changed?)"
             % (seam_step, LONG_LOOP_SEAM_STEP, REFERENCE_WAV))
    if abs(ratio_median - LONG_LOOP_SEAM_MEDIAN_RATIO) > 1e-3:
        fail("the seam step is %.4f x the median adjacent step, the table records %.4f"
             % (ratio_median, LONG_LOOP_SEAM_MEDIAN_RATIO))
    if abs(ratio_rms - LONG_LOOP_SEAM_RMS_RATIO) > 1e-3:
        fail("the seam step is %.4f x the rms adjacent step, the table records %.4f"
             % (ratio_rms, LONG_LOOP_SEAM_RMS_RATIO))
    if ratio_median > LONG_LOOP_CLEAN_LIMIT:
        fail("the whole-file loop's seam measures %.3f x the median step, over the %.2f clean bar: the "
             "longest clean loop is no longer the whole recording" % (ratio_median, LONG_LOOP_CLEAN_LIMIT))

    # 3. THE SEARCH IS WHY THIS IS "FOUND", NOT ASSUMED. Moving the loop start forward shortens the loop
    # and makes the seam WORSE; those next-longest candidates are clicks. If that ever stops being true,
    # the chosen point is no longer the unique longest clean loop and this table must be re-measured.
    worse = []
    for block in LONG_LOOP_WORSE_STARTS:
        worse_start = block * LONG_LOOP_GRID
        worse_len = grid_end - worse_start
        worse_step = abs(float(samples[worse_start]) - float(samples[worse_start + worse_len - 1]))
        worse_ratio = worse_step / median_step
        worse.append(worse_ratio)
        if worse_ratio < LONG_LOOP_WORSE_MIN_RATIO:
            fail("loop start block %d measures %.3f x median (not a click); the whole-recording loop is "
                 "not the unique longest clean loop any more" % (block, worse_ratio))
    blocks = length // LONG_LOOP_GRID
    if length % LONG_LOOP_GRID != 0 or blocks != LONG_LOOP_BLOCKS:
        fail("the long loop is %d sample(s), not %d whole %d-sample block(s)" % (length, blocks,
                                                                                LONG_LOOP_GRID))
    if blocks * 16 != LONG_LOOP_SAMPLE_BYTES:
        fail("the long loop's SPU-ADPCM size moved: %d block(s) x 16 = %d, not %d"
             % (blocks, blocks * 16, LONG_LOOP_SAMPLE_BYTES))
    return {
        "start": start, "end": grid_end, "length": length, "trimmed": trimmed, "blocks": blocks,
        "bytes": blocks * 16, "seam_step": seam_step, "ratio_median": ratio_median,
        "ratio_rms": ratio_rms, "worse": worse, "median_step": median_step, "rms_step": rms_step,
    }


def measure_capture_cycle(pcm, rate_hz):
    """Re-measure the capture's loop cycle and cut ONE CYCLE at the seam-exact phase.

    The oracle capture's steady region repeats with the driver's loop cycle -- measured
    sample-stable across 15 seconds at ZONE_CYCLE_PERIOD_SAMPLES -- so the cycle is cut at the
    phase where the period repeats with the smallest seam step (measured 0: an exact repeat).
    Every number is re-measured here and must land on the pinned constants; a replaced capture
    moves them and fails rather than baking a different loop silently.
    """
    import numpy as np
    samples = np.asarray(pcm, dtype=np.float64)
    rate = float(rate_hz)
    lo = int(ZONE_STEADY_WINDOW_S[0] * rate)
    hi = int(ZONE_STEADY_WINDOW_S[1] * rate)
    if hi - lo < 4 * ZONE_CYCLE_PERIOD_SAMPLES + 2:
        fail("the steady window %d..%d is too short for the cycle search"
             % (lo, hi))
    region = samples[lo:hi]
    x = region - region.mean()
    two_seconds = int(rate) * 2
    ac = np.correlate(x[:two_seconds], x[:two_seconds], "full")[two_seconds - 1:]
    ac /= ac[0] if ac[0] > 0 else 1.0
    center = int(round(ZONE_CYCLE_PERIOD_SAMPLES))
    window = ac[center - 40:center + 40]
    peak = int(np.argmax(window)) + center - 40
    y0, y1, y2 = ac[peak - 1], ac[peak], ac[peak + 1]
    denom = (y0 - 2 * y1 + y2)
    delta = 0.5 * (y0 - y2) / denom if denom != 0 else 0.0
    period = peak + delta
    if abs(period - ZONE_CYCLE_PERIOD_SAMPLES) > 0.05:
        fail("the capture's loop cycle measures %.3f samples, the table pins %.3f -- %s has changed?"
             % (period, ZONE_CYCLE_PERIOD_SAMPLES, ZONE_WAV))
    length = int(round(period))
    best = (None, None)
    for t0 in range(0, len(region) - length - 1):
        seam = abs(float(region[t0]) - float(region[t0 + length]))
        if best[0] is None or seam < best[0]:
            best = (seam, t0)
    seam, t0 = best
    if t0 != ZONE_CYCLE_T0:
        fail("the cycle's seam-exact cut point is %d inside the search region, not the pinned %d"
             % (t0, ZONE_CYCLE_T0))
    return {
        "period": period, "length": length, "t0": t0, "absolute_t0": lo + t0,
        "cycle": region[t0:t0 + length],
    }


def build_zone_cycle(cycle, capture_rate, key, repeats):
    """One zone's stored take: `repeats` consecutive cycles transposed to `key`, grid+tuned.

    The transposition, the grid trim and the tuning are ONE periodic read over the repeated
    cycles: every cycle boundary of the capture repeats sample-exactly (the period is
    sample-stable), so the loop seam is the stream's own continuation at any length, and the read
    lands the loop on a whole 28-sample block count with the residual length error absorbed as a
    content pitch shift (at most a few cents, folded into the take rather than the row's tuning
    fields). A down transpose STRETCHES the loop: key 33 -> a 632 ms loop of the stream divided
    by 16, the hardware's own low sound. The repeats carry the stream's ~9 %-per-cycle drift
    (see ZONE_BASE_CYCLES): a ONE-cycle loop freezes it, which the user heard as a bandpass-like
    coloration.
    """
    import numpy as np
    # THE CAPTURE IS 32 kHz (SNESAPU); the stored take is 44.1 kHz (the install's storedRateHz).
    # Periodic resample first -- the read index wraps, so the conversion keeps the cycle's seam.
    src = np.asarray(cycle, dtype=np.float64)
    n44 = int(round(len(src) * 44100.0 / capture_rate))
    spec = np.fft.rfft(src)
    s44 = np.zeros(n44 // 2 + 1, dtype=complex)
    k = min(len(spec), n44 // 2 + 1)
    s44[:k] = spec[:k]
    buf = np.tile(np.fft.irfft(s44, n=n44), repeats)
    stretch = 2.0 ** ((ZONE_RENDER_KEYS[2] - key) / 12.0)   # key 73 is the capture's own pitch
    natural = len(buf) * stretch
    blocks = max(int(round(natural / ZONE_GRID)), 4)
    total = blocks * ZONE_GRID
    idx = np.arange(total) * (len(buf) / total)
    i0 = idx.astype(np.int64) % len(buf)
    i1 = (i0 + 1) % len(buf)
    frac = idx - np.floor(idx)
    out = buf[i0] * (1 - frac) + buf[i1] * frac
    return np.clip(out, -32000, 32000).astype(np.int16), total


def sha256_hex(data):
    return hashlib.sha256(data).hexdigest()


def read_spc(path):
    with open(path, "rb") as handle:
        data = handle.read()
    if not data.startswith(SPC_SIGNATURE):
        fail("%s is not an .spc snapshot" % path)
    if len(data) < 0x10180:
        fail("%s is shorter than an .spc header + ARAM + DSP block" % path)
    return data


def spc_title(data):
    has_tag = len(data) > 0x22 and data[0x21] == 0x1A
    if not has_tag:
        return "", ""
    text = lambda off, n: "".join(chr(b) for b in data[off:off + n] if 32 <= b < 127).strip()
    return text(0x2E, 32), text(0x4E, 32)


def walk_brr(aram, start, cap=0x400):
    """(endOffset, blocks) for the BRR stream starting at `start`, or (start, 0) when it never ends."""
    at = start
    for _ in range(cap):
        if at + 9 > len(aram):
            return start, 0
        header = aram[at]
        at += 9
        if header & 1:
            return at, (at - start) // 9
    return start, 0


def dir_entry(aram, dir_page, slot):
    at = dir_page + 4 * slot
    if at + 4 > len(aram):
        return None
    return {
        "start": aram[at] | (aram[at + 1] << 8),
        "loop": aram[at + 2] | (aram[at + 3] << 8),
    }


def c_string(text):
    return '"' + text.replace('\\', '\\\\').replace('"', '\\"') + '"'


def byte_array(values, indent):
    pad = " " * indent
    lines = []
    for at in range(0, len(values), 12):
        chunk = ", ".join("0x%02X" % v for v in values[at:at + 12])
        lines.append(pad + chunk + ",")
    return "\n".join(lines)


def load_json(path):
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle)


def read_wav_mono16(path):
    """(sampleRate, [int16]) for a mono/stereo 16-bit PCM WAV; fails loudly otherwise."""
    import struct
    with open(path, "rb") as handle:
        data = handle.read()
    if len(data) < 44 or data[0:4] != b"RIFF" or data[8:12] != b"WAVE":
        fail("%s is not a RIFF/WAVE file" % path)
    at = 12
    channels = 1
    rate = 44100
    bits = 16
    while at + 8 <= len(data):
        cid = data[at:at + 4]
        size = struct.unpack("<I", data[at + 4:at + 8])[0]
        if cid == b"fmt " and at + 24 <= len(data):
            channels = struct.unpack("<H", data[at + 10:at + 12])[0]
            rate = struct.unpack("<I", data[at + 12:at + 16])[0]
            bits = struct.unpack("<H", data[at + 22:at + 24])[0]
        elif cid == b"data":
            if bits != 16 or channels < 1:
                fail("%s is %d-bit / %d-channel; 16-bit PCM is required" % (path, bits, channels))
            frames = min(size // (2 * channels), (len(data) - (at + 8)) // (2 * channels))
            mono = []
            for f in range(frames):
                total = 0
                for c in range(channels):
                    off = at + 8 + (f * channels + c) * 2
                    total += struct.unpack("<h", data[off:off + 2])[0]
                mono.append(total // channels)
            return rate, mono
        at += 8 + size + (size & 1)
    fail("%s has no data chunk" % path)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--report", action="store_true", help="print the checks and summary; do not write")
    parser.add_argument("--check", action="store_true",
                        help="compare the checked-in header with what the evidence would produce")
    args = parser.parse_args(argv)
    try:
        return run(args)
    except Failure as error:
        print("FAIL: %s" % error, file=sys.stderr)
        return 1


def run(args):
    if not os.path.exists(INDEX):
        fail("capture index not found at %s; run tools/capture_streamed_sample.py first" % INDEX)
    index = load_json(INDEX)
    fixtures = {row["slug"]: row for row in index.get("fixtures", [])}
    if sorted(fixtures) != sorted(slug for slug, *_ in EXPECTED):
        fail("the capture index holds %d fixtures (%s), expected the %d named ones (%s)"
             % (len(fixtures), ", ".join(sorted(fixtures)), len(EXPECTED),
                ", ".join(slug for slug, *_ in EXPECTED)))

    captures = []       # dicts for kStreamedSampleCaptures
    played_rows = []    # dicts for kStreamedSamplePlayedRows
    animated_rows = []  # dicts for kStreamedSampleAnimatedRows
    frame_refs = []     # (bytes object, sha256 hex) for kStreamedSampleFrames
    frame_blob = bytearray()

    for slug, fixture_rel, want_title, game, want_played, min_frames in EXPECTED:
        capture = fixtures[slug]
        path = os.path.join(REPO, fixture_rel.replace("/", os.sep))
        if not os.path.exists(path):
            fail("%s: fixture missing at %s (the capture is worthless without the file it measured)" % (slug, path))
        data = read_spc(path)
        title, game_title = spc_title(data)
        digest = sha256_hex(data)
        if digest != capture["spc_sha256"]:
            fail("%s: fixture sha256 is %s but the capture recorded %s" % (slug, digest, capture["spc_sha256"]))
        if title != want_title:
            fail("%s: fixture title is %r, expected %r" % (slug, title, want_title))
        if title != capture["title"]:
            fail("%s: capture title is %r but the fixture says %r" % (slug, capture["title"], title))
        window = capture.get("window") or []
        if len(window) != 2 or window[1] <= window[0]:
            fail("%s: capture window is %r" % (slug, window))
        frames_covered = int(capture.get("frames_covered") or 0)
        samples = int(capture.get("samples") or 0)
        emulated = float(capture.get("emulated_seconds") or 0.0)
        if frames_covered < min_frames:
            fail("%s: capture covered %d frames, fewer than the %d this table claims"
                 % (slug, frames_covered, min_frames))
        if samples < MIN_SAMPLES:
            fail("%s: only %d complete state samples" % (slug, samples))
        if emulated < MIN_EMULATED_SECONDS:
            fail("%s: only %.3f emulated seconds" % (slug, emulated))
        decisive = capture.get("decisive_animated_played_slots") or []
        if decisive:
            fail("%s: the capture found a PLAYED slot whose payload streams: %s. That is new information "
                 "and this table refuses to bake it silently: wire the row through the bank builder / "
                 "Player animator / export trade first, then teach this generator to emit kind 1."
                 % (slug, decisive))
        played = sorted(int(s["slot"]) for s in capture.get("played_slots") or [])
        if played != sorted(want_played):
            fail("%s: played slots are %s, expected %s" % (slug, played, sorted(want_played)))

        aram = data[0x100:0x10100]
        dsp = data[0x10100:0x10180]
        dir_page = dsp[0x5D] << 8
        played_records = []
        for slot in played:
            source = next((s for s in capture["played_slots"] if int(s["slot"]) == slot), None)
            if source is None:
                fail("%s: slot %d missing from the capture's played slots" % (slug, slot))
            entry = dir_entry(aram, dir_page, slot)
            if entry is None or entry["start"] in (0, 0xFFFF):
                fail("%s: slot %d has no DIR entry in the fixture" % (slug, slot))
            end, blocks = walk_brr(aram, entry["start"])
            if blocks == 0:
                fail("%s: slot %d's BRR walk never terminates in the fixture" % (slug, slot))
            payload = aram[entry["start"]:end]
            payload_sha = sha256_hex(payload)
            if payload_sha != source.get("spc_payload_sha256"):
                fail("%s: slot %d payload sha256 is %s in the file but %s in the capture"
                     % (slug, slot, payload_sha, source.get("spc_payload_sha256")))
            if int(source.get("verdict") != "static") != 0:
                fail("%s: slot %d verdict is %r, this generator only bakes static played rows"
                     % (slug, slot, source.get("verdict")))
            voices = source.get("voices") or []
            mask = 0
            for voice in voices:
                if int(voice.get("sounding_frames") or 0) > 0:
                    mask |= 1 << int(voice["voice"])
            if mask == 0:
                fail("%s: slot %d is listed as played but no voice ever sounded a note on it" % (slug, slot))
            played_records.append({
                "slot": slot,
                "start": entry["start"],
                "loop": entry["loop"],
                "length": len(payload),
                "sha256": payload_sha,
                "voices": mask,
                "verdict": 0,
            })
        for record in played_records:
            played_rows.append({"capture": len(captures), **record})
        animated = [int(s) for s in capture.get("animated_slots") or []]
        # The capture's "animated" list holds echo-overlapping spans and stale DIR entries too; only a
        # real, terminated, non-echo payload below the DIR page is a candidate for this table.
        real_animated = []
        for slot in animated:
            entry = dir_entry(aram, dir_page, slot)
            if entry is None or entry["start"] in (0, 0xFFFF):
                continue
            payload_map = (capture.get("payload_sha256_by_slot") or {}).get(str(slot)) or {}
            if payload_map.get("echo_overlap"):
                continue
            end, blocks = walk_brr(aram, entry["start"])
            if blocks == 0:
                continue
            if payload_map.get("verdict") != "animated":
                continue
            if payload_map.get("kind") != "below_dir_page":
                # A stale entry pointing into driver state is not sample data; the capture says so and
                # this table does not carry it.
                continue
            real_animated.append((slot, entry, end, payload_map))
        if game == "ct" and PWM_SLOT not in [slot for slot, *_ in real_animated]:
            fail("%s: the CT resident PWM pulse (slot %d) was not recorded as animated" % (slug, PWM_SLOT))
        for slot, entry, end, payload_map in real_animated:
            if slot == PWM_SLOT and game == "ct":
                continue  # the focus capture below owns this one
            fail("%s: DIR payload slot %d at $%04X is animated and is not the resident PWM pulse; this "
                 "table has no support for a streamed SAMPLE row yet (kind 1)" % (slug, slot, entry["start"]))
        captures.append({
            "slug": slug,
            "title": title,
            "game": game,
            "sha256": digest,
            "first_frame": int(window[0]),
            "last_frame": int(window[1]),
            "frames_covered": frames_covered,
            "samples": samples,
            "played": len(played_records),
            "animated": len(real_animated),
        })

    # ---- the ONE genuinely streamed payload: CT's resident PWM pulse (focus capture) ----------------
    pwm_focus_path = os.path.join(STREAM_DIR, PWM_FOCUS_SLUG + ".focus.json")
    if not os.path.exists(pwm_focus_path):
        fail("the focus capture of the CT resident PWM pulse is missing (%s)" % pwm_focus_path)
    focus = load_json(pwm_focus_path)
    focus_slot = next((s for s in focus["payload"]["slots"] if int(s["slot"]) == PWM_SLOT), None)
    if focus_slot is None:
        fail("the focus capture does not contain slot %d" % PWM_SLOT)
    pwm_capture = next(i for i, row in enumerate(captures) if row["slug"] == PWM_FOCUS_SLUG)
    states = focus_slot.get("states") or []
    update_hz = float(focus_slot.get("update_rate_hz") or 0.0)
    if focus_slot.get("verdict") != "animated":
        fail("the resident PWM slot %d is not animated in the focus capture" % PWM_SLOT)
    if not (PWM_MIN_RATE_HZ <= update_hz <= PWM_MAX_RATE_HZ):
        fail("the resident PWM write rate is %.4f Hz, outside the expected %.1f..%.1f Hz"
             % (update_hz, PWM_MIN_RATE_HZ, PWM_MAX_RATE_HZ))
    intervals = focus_slot.get("intervals") or {}
    if int(intervals.get("median") or 0) != 1:
        fail("the resident PWM median write interval is %r emulated frames, expected 1"
             % intervals.get("median"))
    if float(intervals.get("mean") or 99.0) > PWM_MAX_MEAN_INTERVAL:
        fail("the resident PWM mean write interval is %r emulated frames, expected <= %.2f"
             % (intervals.get("mean"), PWM_MAX_MEAN_INTERVAL))
    histogram = intervals.get("histogram") or {}
    one_frame = int(histogram.get("1") or 0)
    counted = int(intervals.get("count") or 0)
    if counted <= 0 or (one_frame / counted) < PWM_MIN_ONE_FRAME_FRACTION:
        fail("only %d of %d resident-PWM write intervals are one emulated frame (expected >= %.0f%%)"
             % (one_frame, counted, PWM_MIN_ONE_FRAME_FRACTION * 100.0))
    if focus_slot.get("length") != 45:
        fail("the resident PWM payload is %r bytes, expected 45" % focus_slot.get("length"))
    if focus_slot.get("loop") != focus_slot.get("start") + 9:
        fail("the resident PWM loop is %r, expected start+9" % focus_slot.get("loop"))
    if len(states) < 31 or len(states) > 256:
        fail("the resident PWM capture holds %d distinct states, expected 31..256" % len(states))
    matching = focus_slot.get("states_matching_file") or []
    if len(matching) != 1:
        fail("the resident PWM capture must name exactly one state equal to the snapshot payload, got %r"
             % matching)
    static_frame = int(matching[0]["state_index"])
    if static_frame < 0 or static_frame >= len(states):
        fail("the static representative state index %d is outside 0..%d" % (static_frame, len(states) - 1))
    sample_frame_shas = set()
    for index, state in enumerate(states):
        raw = bytes.fromhex(state.get("hex") or "")
        if len(raw) != focus_slot["length"]:
            fail("state %d is %d bytes, expected %d" % (index, len(raw), focus_slot["length"]))
        end, blocks = walk_brr(raw, 0)
        if blocks != 5 or end != len(raw):
            fail("state %d is not a 5-block BRR payload (walked %d blocks to %d of %d)"
                 % (index, blocks, end, len(raw)))
        # THE LOOP POINT IS THE DIRECTORY'S ($1DCB = start+9, block 1), not the BRR header's LOOP bit:
        # every state carries header $02 on block 0 (the bit is set, END is not) and $C3 (END|LOOP) on the
        # last block, which is exactly what the fixture holds too.
        if not (raw[-9] & 3) == 3:
            fail("state %d's last BRR block is not END|LOOP" % index)
        if sha256_hex(raw) != state.get("sha256"):
            fail("state %d's bytes do not hash to its recorded sha256" % index)
        sample_frame_shas.add(state["sha256"])
    if matching[0]["sha256"] != sha256_hex(
            bytes.fromhex(states[static_frame]["hex"])):
        fail("the named static representative does not hash to its own state bytes")
    # The snapshot's own slot-16 payload must be the static representative recorded above.
    lavos = next(row for row in EXPECTED if row[0] == PWM_FOCUS_SLUG)
    lavos_path = os.path.join(REPO, lavos[1].replace("/", os.sep))
    lavos_data = read_spc(lavos_path)
    lavos_aram = lavos_data[0x100:0x10100]
    entry = dir_entry(lavos_aram, lavos_data[0x10100:0x10180][0x5D] << 8, PWM_SLOT)
    end, blocks = walk_brr(lavos_aram, entry["start"])
    if sha256_hex(lavos_aram[entry["start"]:end]) != matching[0]["sha256"]:
        fail("the focus capture's static representative is not the snapshot's slot-%d payload" % PWM_SLOT)
    frame_refs_for_pwm = []
    for index, state in enumerate(states):
        raw = bytes.fromhex(state["hex"])
        frame_refs_for_pwm.append((len(frame_blob), len(raw)))
        frame_blob.extend(raw)
    animated_rows.append({
        "capture": pwm_capture,
        "slot": PWM_SLOT,
        "kind": 0,  # 0 = the resident PWM pulse, already modelled by AkaoBank::PwmPulse
        "start": int(focus_slot["start"]),
        "loop": int(focus_slot["loop"]),
        "length": int(focus_slot["length"]),
        "update_hz": update_hz,
        "static_frame": static_frame,
        "frames": len(states),
        "first_frame": 0,
    })
    frame_refs.extend(frame_refs_for_pwm)

    streamed_sample_rows = [row for row in animated_rows if row["kind"] == 1]
    if len(streamed_sample_rows) != EXPECTED_STREAMED_SAMPLE_ROWS:
        fail("%d streamed SAMPLE row(s) were found; this table expects %d. Finding one is the point of the "
             "round, but it must be wired through the bank builder, the Player animator and the export "
             "trade first, and the generator taught to emit it -- not baked silently."
             % (len(streamed_sample_rows), EXPECTED_STREAMED_SAMPLE_ROWS))

    # ---- THE STREAMED NOISE INSTRUMENT: identity + reference character ---------------------------------
    noise_rows = []
    for capture_index, capture in enumerate(captures):
        for played in played_rows:
            if played["capture"] != capture_index:
                continue
            if played["sha256"] != NOISE_INSTRUMENT_SHA256:
                continue
            if played["length"] != NOISE_INSTRUMENT_BYTES:
                fail("%s slot %d carries the resident noise sample's sha256 but %d bytes, expected %d"
                     % (capture["slug"], played["slot"], played["length"], NOISE_INSTRUMENT_BYTES))
            fixture = next(row for row in EXPECTED if row[0] == capture["slug"])
            data = read_spc(os.path.join(REPO, fixture[1].replace("/", os.sep)))
            aram = data[0x100:0x10100]
            entry = dir_entry(aram, data[0x10100:0x10180][0x5D] << 8, played["slot"])
            if entry["loop"] - entry["start"] != NOISE_INSTRUMENT_LOOP_BYTES:
                fail("%s slot %d: the resident noise sample's loop is +%d, expected +%d"
                     % (capture["slug"], played["slot"], entry["loop"] - entry["start"],
                        NOISE_INSTRUMENT_LOOP_BYTES))
            noise_rows.append({"capture": capture_index, "slot": played["slot"], "game": capture["game"]})
    if len(noise_rows) < NOISE_INSTRUMENT_MIN_ROWS:
        fail("the resident noise sample was found in %d captured fixture(s), expected >= %d (FF6 Strong "
             "Wind, FF5 Musica Machina, CT Voice of Lavos)" % (len(noise_rows), NOISE_INSTRUMENT_MIN_ROWS))
    games = {row["game"] for row in noise_rows}
    if games != {"ff6", "ff5", "ct"}:
        fail("the resident noise sample must appear in all three captured driver families, found %s"
             % sorted(games))
    reference_path = os.path.join(REPO, REFERENCE_WAV)
    if not os.path.exists(reference_path):
        fail("the reference audio %s is missing; the streamed noise instrument's character is anchored on "
             "it and this table refuses to bake a different one" % REFERENCE_WAV)
    with open(reference_path, "rb") as handle:
        if sha256_hex(handle.read()) != REFERENCE_SHA256:
            fail("%s is not the reference recording this table was built from (sha256 differs)"
                 % REFERENCE_WAV)
    reference_rate, reference_pcm = read_wav_mono16(reference_path)
    if abs(reference_rate - REFERENCE_RATE_HZ) > 0.5:
        fail("%s is %d Hz, expected %.0f Hz" % (REFERENCE_WAV, reference_rate, REFERENCE_RATE_HZ))
    if len(reference_pcm) < 4410:
        fail("%s is only %d samples" % (REFERENCE_WAV, len(reference_pcm)))
    # The cuts are at 44.1 kHz; the bank builder resamples each cut onto the row's own loop duration, so a
    # frame must hold at least one full cut for the shortest loop the corpus has (the resident sample's
    # loop body is 2 BRR blocks = 32 samples at 32 kHz = 44 at 44.1 kHz; keep a margin).
    if len(reference_pcm) < 2048:
        fail("the reference recording is too short for deterministic frame cuts")
    # THE LONG LOOP POINT (the PS1/PS2 export sample). Measured from the same PCM the header embeds, with
    # hard checks against the baked constants; see the constants' block for what the numbers mean.
    long_loop = measure_long_loop(reference_pcm)

    # THE ZONE SAMPLES (docs/172 section 6; see the constants' block): ONE oracle capture of the
    # user's one-note fixture through spcplay, its loop cycle measured and cut at the seam-exact
    # phase, transposed to the three zone anchors by periodic resampling with the grid trim folded
    # in (tuned exactly), baked as the arrays the multi-zone install appends for the FF5/SD2 and
    # FF6 routes. The single dark reference above stays what the CT SRCN-7 route carries.
    capture_path = os.path.join(REPO, ZONE_WAV)
    if not os.path.exists(capture_path):
        fail("the oracle capture %s is missing; the multi-zone noise instrument is anchored on it "
             "and this table refuses to bake without it (render it with the spc_oracle MCP: "
             "spc_render solo_channels='3' on scratch/ff5_stream/for_user/"
             "ff5noise_ONE_NOTE_no_fade.spc)" % ZONE_WAV)
    with open(capture_path, "rb") as handle:
        if sha256_hex(handle.read()) != ZONE_SHA256:
            fail("%s is not the oracle capture this table was built from (sha256 differs)"
                 % ZONE_WAV)
    capture_rate, capture_pcm = read_wav_mono16(capture_path)
    if abs(capture_rate - ZONE_RATE_HZ) > 0.5:
        fail("%s is %d Hz, expected %.0f Hz" % (ZONE_WAV, capture_rate, ZONE_RATE_HZ))
    import numpy as np
    onset = int(ZONE_NOISE_ONSET_S * capture_rate)
    head = capture_pcm[:onset]
    if float(np.sqrt(np.mean(np.asarray(head, dtype=np.float64) ** 2))) > 100.0:
        fail("%s's lead-in (before %.1f s) is not silent -- the fixture changed?"
             % (ZONE_WAV, ZONE_NOISE_ONSET_S))
    cut = measure_capture_cycle(capture_pcm, capture_rate)
    zones = []
    for index, key in enumerate(ZONE_RENDER_KEYS):
        pcm16, total = build_zone_cycle(cut["cycle"], capture_rate, key, ZONE_BASE_CYCLES[index])
        zones.append({
            "unity": key,  # a target row with undoed unity V plays this at unity V + key - 71
            "pcm": [int(v) for v in pcm16],
            "start": 0,
            "end": total,
            "length": total,
            "blocks": total // 28,
            "bytes": total // 28 * 16,
        })

    header = render_header(captures, played_rows, animated_rows, frame_refs, bytes(frame_blob),
                           focus.get("fixture", {}).get("path", ""), noise_rows, reference_pcm,
                           long_loop, zones)
    # THE PROVENANCE STAMP IS check_generated_provenance.py's LINE, not this generator's: keep the one the
    # header already carries (its digest covers this generator's source, which did not change) so a
    # regenerate from new evidence does not silently drop the gate's line. `--check` compares without it.
    stamp_prefix = "// GENERATED-PROVENANCE "
    existing = open(OUT, "r", encoding="utf-8", newline="").read() if os.path.exists(OUT) else ""
    stamp = next((line for line in existing.split("\n")[:40] if line.startswith(stamp_prefix)), "")
    if stamp:
        lines = header.split("\n")
        lines.insert(1, stamp)
        header = "\n".join(lines)
    if args.check:
        def unstamped(text):
            return "\n".join(line for line in text.split("\n") if not line.startswith(stamp_prefix))
        if unstamped(existing) != unstamped(header):
            print("FAIL: %s does not match the capture evidence; regenerate it" % OUT, file=sys.stderr)
            return 1
        print("ok: %s matches the capture evidence" % os.path.relpath(OUT, REPO))
        return 0
    summary(captures, played_rows, animated_rows, noise_rows, long_loop, zones)
    if args.report:
        print("\n--report: nothing written")
        return 0
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(header)
    print("wrote %s (%d bytes)" % (os.path.relpath(OUT, REPO), len(header)))
    return 0


def summary(captures, played_rows, animated_rows, noise_rows, long_loop, zones):
    print("%-30s %-8s %-5s %-6s %-6s %-6s %s" %
          ("fixture", "game", "frame", "frames", "played", "static", "verdict"))
    for row in captures:
        print("%-30s %-8s %4d-%-4d %6d %6d %6d %s" %
              (row["slug"], row["game"], row["first_frame"], row["last_frame"],
               row["frames_covered"], row["played"], row["played"], "static"))
    print("\n%d captures, %d played slot rows (all static under SPC playback), %d animated DIR payload(s): %s" %
          (len(captures), len(played_rows), len(animated_rows),
           ", ".join("slot %d kind %d %.2f Hz %d frames"
                     % (row["slot"], row["kind"], row["update_hz"], row["frames"])
                     for row in animated_rows)))
    print("streamed noise instrument (cpu/ARAM streaming, synthesized from %s): %d row(s): %s" %
          (REFERENCE_WAV, len(noise_rows),
           ", ".join("%s slot %d" % (row["game"], row["slot"]) for row in noise_rows)))
    print("long loop point of %s: start sample %d, end %d, length %d (%.6f s, %d blocks, %d bytes); "
          "seam step %.1f = %.4f x median / %.4f x rms adjacent step (clean bar %.1f, click rule %.1f); "
          "next-longest starts measure %s x median -> clicks; %d tail sample(s) trimmed to the grid"
          % (REFERENCE_WAV, long_loop["start"], long_loop["end"], long_loop["length"],
             long_loop["length"] / REFERENCE_RATE_HZ, long_loop["blocks"], long_loop["bytes"],
             long_loop["seam_step"], long_loop["ratio_median"], long_loop["ratio_rms"],
             LONG_LOOP_CLEAN_LIMIT, LONG_LOOP_CLICK_RULE,
             "/".join("%.2f" % r for r in long_loop["worse"]), long_loop["trimmed"]))
    for loop in zones:
        print("zone render key %d: %d blocks (%d bytes, unity V + %d - %d); loop %.1f ms"
              % (loop["unity"], loop["blocks"], loop["bytes"],
                 loop["unity"], ZONE_RENDER_ROW_UNITY, loop["length"] / 44100.0 * 1000.0))


def render_header(captures, played_rows, animated_rows, frame_refs, frame_blob, focus_path, noise_rows,
                  reference_pcm, long_loop, zones):
    out = []
    out.append("// GENERATED FILE -- do not edit by hand; edit tools/make_streamed_sample_table.py and re-run it.")
    out.append("//")
    out.append("// WHAT THIS FILE IS FOR. The user's ruling for the driver-rewritten \"pitched noise\" instrument")
    out.append("// is the PWM trade, verbatim: \"we do it like we did the pulse width modulation. It only PLAYS in")
    out.append("// our player, and plays in the driver because the driver does it in real time, but then when it")
    out.append("// converts to Playstation we use the sample, fair trade?\" This table is the MEASURED half of that")
    out.append("// trade: per fixture and per DIR slot, whether the SPC700 driver rewrites a sample payload while a")
    out.append("// voice plays it. It is the only place that answer becomes code -- the bank builder joins a loaded")
    out.append("// snapshot to these rows by slot + payload sha256 and attaches an animation ONLY for a row whose")
    out.append("// verdict is animated.")
    out.append("//")
    out.append("// THE MEASUREMENT (docs/94 section 6D4; evidence: tools/capture_streamed_sample.py, 12 fixtures,")
    out.append("// 31,769 emulated frames, 10,637 complete state samples, every captured frame stored per fixture):")
    out.append("//   * NO PLAYED SAMPLE PAYLOAD IS REWRITTEN IN ANY OF THE 12 FIXTURES. The named test set is")
    out.append("//     FF6 \"Strong Wind\" (slots 3 and 4 -- the \"pitched noise\" modulator SRCN 4 and its carrier),")
    out.append("//     FF6 \"Slam Shuffle\" (slots 1-7, including SRCN 7), FF5 \"Musica Machina\" (8 played slots) and")
    out.append("//     CT \"Voice of Lavos\" (slots 1, 4, 6, 32, 33); the other eight are the CT/FF6 ambient sound")
    out.append("//     effect rips (Blackbird Outside, Earthquake, Rain and Flowing Water, Tsunami, Fall of Zeal,")
    out.append("//     Ocean Waves, Time Vortex, Rumbling), captured because a streamed noise payload is most")
    out.append("//     plausible there. Every played slot is STATIC over the whole captured window.")
    out.append("//   * The one genuinely animated sample-area payload in the corpus is Chrono Trigger's RESIDENT PWM")
    out.append("//     PULSE, DIR slot 16 at ARAM $1DC2/$1DCB: 5 BRR blocks (45 bytes), rewritten once per emulated")
    out.append("//     frame (%.2f Hz measured), 62 distinct payload states. It is NOT played by any voice in any" % (animated_rows[0]["update_hz"] if animated_rows else 0.0))
    out.append("//     of the 12 fixtures, and it already has its own model (`AkaoBank::PwmPulse`, docs/94 section 6);")
    out.append("//     the capture row is here as the frame-exact evidence and as the mechanism's regression data.")
    out.append("//   * The APU's own noise GENERATOR is a different thing and is not ARAM data at all: it is the")
    out.append("//     S-DSP LFSR, and its clock is carried in the model as `0xAC` bit 7 + the 5-bit NCK")
    out.append("//     (`akseq/chip/snes_noise.h`). That clock was wrong in the PLAYER (the cue dropped bit 7) and is")
    out.append("//     fixed in player.cpp; nothing about it is sample streaming.")
    out.append("//")
    out.append("// WHY THE STREAMED-SAMPLE ROW COUNT IS ZERO. `kind == 1` would be a played SAMPLE row the generic")
    out.append("// `AkaoBank::StreamedSample` animator must carry. The capture found none, and the generator HARD-FAILS")
    out.append("// if a future capture finds one without the bank builder / Player / export trade being wired for it.")
    out.append("// Inventing one here would be exactly the guess this round exists to avoid.")
    out.append("//")
    out.append("// PROVENANCE. Fixture sha256 (whole .spc file), measured window and played-slot count per capture")
    out.append("// are in kStreamedSampleCaptures; the capture tool is tools/capture_streamed_sample.py, the focus")
    out.append("// evidence for the resident pulse is %s. The capture reads the emulated ARAM" % os.path.basename(focus_path or "999_Voice_of_Lavos.focus.json"))
    out.append("// once per observed emulated frame and the whole 64 KiB every 30 frames, and the survey JSON's")
    out.append("// frame-delta histogram states how dense that was; the focus pass is one sample per frame (mean")
    out.append("// interval 1.018 frames) and is where the 59.05 Hz rate comes from.")
    out.append("")
    out.append("#pragma once")
    out.append("")
    out.append("#include <cstddef>")
    out.append("#include <cstdint>")
    out.append("")
    out.append("namespace akseq::codec::snes {")
    out.append("")
    out.append("// One captured fixture. `game` is the driver family the `.spc` probes as (ct/ff6/ff5); the bank")
    out.append("// builder looks its loaded snapshot up by `spcSha256`, so a song that was not captured simply has")
    out.append("// no row (and therefore no animation and no capture sentence) rather than borrowing a neighbour's.")
    out.append("struct StreamedSampleCaptureRow {")
    out.append("  const char* game;")
    out.append("  const char* title;")
    out.append("  const char* slug;")
    out.append("  const std::uint8_t* spcSha256;  // 32 bytes")
    out.append("  std::uint32_t firstFrame;")
    out.append("  std::uint32_t lastFrame;")
    out.append("  std::uint32_t framesCovered;")
    out.append("  std::uint32_t samples;")
    out.append("  std::uint16_t playedSlots;")
    out.append("  std::uint16_t staticPlayedSlots;")
    out.append("  std::uint16_t animatedPlayedSlots;  // 0 in every capture: hard-checked by the generator")
    out.append("  std::uint16_t animatedDirPayloads;  // animated payloads incl. the resident PWM pulse (not played)")
    out.append("};")
    out.append("")
    out.append("// One PLAYED DIR slot's measured payload. `payloadSha256` is the payload the SNAPSHOT holds, i.e.")
    out.append("// the bytes the bank row was transcoded from -- the join key. `soundingVoices` is a bitmask of the")
    out.append("// voices that selected this SRCN while sounding, so a report can say which channel played it.")
    out.append("struct StreamedSamplePlayedRow {")
    out.append("  std::uint16_t capture;  // index into kStreamedSampleCaptures")
    out.append("  std::uint8_t slot;")
    out.append("  std::uint8_t verdict;   // 0 static, 1 animated")
    out.append("  std::uint16_t aramStart;")
    out.append("  std::uint16_t aramLoop;")
    out.append("  std::uint16_t payloadBytes;")
    out.append("  std::uint8_t soundingVoices;")
    out.append("  std::uint8_t reserved = 0;")
    out.append("  const std::uint8_t* payloadSha256;  // 32 bytes")
    out.append("};")
    out.append("")
    out.append("// A DIR payload that genuinely changes. `kind == 0` is Chrono Trigger's resident PWM pulse,")
    out.append("// which `AkaoBank::PwmPulse` already models (the frames here are the captured evidence and the")
    out.append("// animator's regression data); `kind == 1` would be a streamed SAMPLE row and there are none.")
    out.append("struct StreamedSampleAnimatedRow {")
    out.append("  std::uint16_t capture;")
    out.append("  std::uint8_t slot;")
    out.append("  std::uint8_t kind;  // 0 = resident PWM pulse (PwmPulse's own model), 1 = streamed sample")
    out.append("  std::uint16_t aramStart;")
    out.append("  std::uint16_t aramLoop;")
    out.append("  std::uint16_t payloadBytes;")
    out.append("  double updateHz;")
    out.append("  std::uint16_t staticFrame;  // the captured state equal to the snapshot's payload")
    out.append("  std::uint16_t frameCount;")
    out.append("  std::uint32_t firstFrame;   // index into kStreamedSampleFrames")
    out.append("};")
    out.append("")
    out.append("// One captured payload state: a byte range in kStreamedSamplePayloads.")
    out.append("struct StreamedSampleFrameRef {")
    out.append("  std::uint32_t offset;")
    out.append("  std::uint16_t bytes;")
    out.append("  std::uint16_t reserved = 0;")
    out.append("};")
    out.append("")
    for index, row in enumerate(captures):
        out.append("inline constexpr std::uint8_t kStreamedCaptureSha%d[32] = {" % index)
        out.append(byte_array(bytes.fromhex(row["sha256"]), 4))
        out.append("};")
    for index, row in enumerate(played_rows):
        out.append("inline constexpr std::uint8_t kStreamedPlayedSha%d[32] = {" % index)
        out.append(byte_array(bytes.fromhex(row["sha256"]), 4))
        out.append("};")
    out.append("")
    out.append("inline constexpr StreamedSampleCaptureRow kStreamedSampleCaptures[] = {")
    for index, row in enumerate(captures):
        out.append("    {%s, %s, %s, kStreamedCaptureSha%d, %d, %d, %d, %d, %d, %d, %d, %d}," %
                   (c_string(row["game"]), c_string(row["title"]), c_string(row["slug"]), index,
                    row["first_frame"], row["last_frame"], row["frames_covered"], row["samples"],
                    row["played"], row["played"], 0, row["animated"]))
    out.append("};")
    out.append("inline constexpr std::size_t kStreamedSampleCaptureCount =")
    out.append("    sizeof(kStreamedSampleCaptures) / sizeof(kStreamedSampleCaptures[0]);")
    out.append("")
    out.append("inline constexpr StreamedSamplePlayedRow kStreamedSamplePlayedRows[] = {")
    for index, row in enumerate(played_rows):
        out.append("    {%d, %d, %d, %d, %d, %d, %d, 0, kStreamedPlayedSha%d}," %
                   (row["capture"], row["slot"], row["verdict"], row["start"], row["loop"],
                    row["length"], row["voices"], index))
    out.append("};")
    out.append("inline constexpr std::size_t kStreamedSamplePlayedRowCount =")
    out.append("    sizeof(kStreamedSamplePlayedRows) / sizeof(kStreamedSamplePlayedRows[0]);")
    out.append("")
    out.append("inline constexpr StreamedSampleFrameRef kStreamedSampleFrames[] = {")
    for ref in frame_refs:
        out.append("    {%d, %d, 0}," % ref)
    out.append("};")
    out.append("inline constexpr std::size_t kStreamedSampleFrameCount =")
    out.append("    sizeof(kStreamedSampleFrames) / sizeof(kStreamedSampleFrames[0]);")
    out.append("")
    out.append("inline constexpr StreamedSampleAnimatedRow kStreamedSampleAnimatedRows[] = {")
    for row in animated_rows:
        out.append("    {%d, %d, %d, %d, %d, %d, %s, %d, %d, %d}," %
                   (row["capture"], row["slot"], row["kind"], row["start"], row["loop"], row["length"],
                    repr(round(row["update_hz"], 4)), row["static_frame"], row["frames"],
                    row["first_frame"]))
    if not animated_rows:
        out.append("    {0, 0, 0, 0, 0, 0, 0.0, 0, 0, 0},")
    out.append("};")
    out.append("inline constexpr std::size_t kStreamedSampleAnimatedRowCount =")
    out.append("    %d;" % len(animated_rows))
    out.append("")
    out.append("// Every captured payload state, concatenated; kStreamedSampleFrames indexes it.")
    out.append("inline constexpr std::uint8_t kStreamedSamplePayloads[] = {")
    out.append(byte_array(frame_blob, 4))
    out.append("};")
    out.append("inline constexpr std::size_t kStreamedSamplePayloadByteCount =")
    out.append("    sizeof(kStreamedSamplePayloads);")
    out.append("")
    # ---- THE STREAMED NOISE INSTRUMENT (the user's correction) --------------------------------------
    out.append("// =============================================================================================")
    out.append("// THE STREAMED NOISE INSTRUMENT: a noise SAMPLE whose contents stream through ARAM.")
    out.append("//")
    out.append("// THE USER'S CORRECTION, verbatim: \"you still have not gotten that streaming noise to work. And")
    out.append("// when I say 'Streaming noise' I do not mean water, I mean a noise sample that is streaming its")
    out.append("// contents through ARAM.\" The per-frame capture above measures .spc PLAYBACK: only the SPC700")
    out.append("// runs there, so the sample it watches is static across every one of the 12 fixtures. The")
    out.append("// streaming the user hears is UPSTREAM of that snapshot -- the game side feeds new contents into")
    out.append("// the APU's ARAM, and an .spc cannot carry it nor an SPC-only emulator reproduce it. So this is")
    out.append("// not a capture row and must not be presented as one.")
    out.append("//")
    out.append("// THE SAMPLE is AKAO's resident SFX noise sample: 45 BRR bytes (5 blocks = 80 samples, the user's")
    out.append("// \"79 sample sound\"), loop at byte %d, and the SAME payload sha256 in every AKAO V3/V4 resident" % NOISE_INSTRUMENT_LOOP_BYTES)
    out.append("// bank -- measured in FF6 \"Strong Wind\" slot 4 (the PMON noise modulator), FF5 \"Musica Machina\"")
    out.append("// slot 4, and CT \"999 Voice of Lavos\" slot 4 (the voice the user calls channel 5). The join is")
    out.append("// that payload sha256, so any game's snapshot carrying the same resident sample matches.")
    out.append("//")
    out.append("// THE TRADE BY TARGET (the user's 2026-10-22 follow-up: an imported backup-noise sample \"wouldn't")
    out.append("// affect our ARAM count because our output wouldn't encode it as a noise sample on SNES drivers")
    out.append("// like FF5/6/CT since it's a driver feature. On PS1 and PS2 though it should be used as a sample")
    out.append("// that eats the aram budget\"):")
    out.append("//   * the PLAYER streams the sample's contents in real time (the driver's own side of the trade,")
    out.append("//     done by us because our player has no SNES CPU);")
    out.append("//   * an SNES-target export is a DRIVER FEATURE: the target's unmodified driver performs the")
    out.append("//     streaming itself and reserves the hardware noise clock for SFX, so NO sample is added and")
    out.append("//     the ARAM budget is NOT charged (the captured static sample stays byte for byte);")
    out.append("//   * a PS1/PS2 export has no driver-side streaming, so the bank carries it as a REAL sample: the")
    out.append("//     reference recording below, looped at the measured long loop point (the constants under the")
    out.append("//     reference PCM), and it IS charged to the ARAM budget by its byte count.")
    out.append("// The stream's contents cannot be captured from a snapshot, so their CHARACTER is the user's own")
    out.append("// reference recording (%s, sha256 %s..." % (REFERENCE_WAV, REFERENCE_SHA256[:16]))
    out.append("// at %.0f Hz): the reference PCM is embedded below and every frame is a deterministic cut from" % REFERENCE_RATE_HZ)
    out.append("// it, so the stream does not repeat in capture order and the bank build is reproducible. The C++")
    out.append("// side resamples each cut onto the row's own loop duration, applies ONE gain that matches the")
    out.append("// captured row's RMS, and re-encodes it as PSX-ADPCM; nothing here claims the driver's exact")
    out.append("// bytes, only the user's stated character and cadence. THE GAIN IS NOT OPTIONAL: it is what makes")
    out.append("// the reference's raw level the instrument's level (measured on the current file: reference rms")
    out.append("// 13,188.3 against the captured row's 13,402.6, so the gain is ~1.016). The earlier round's")
    out.append("// \"very quiet reference (rms 152.9, -39 dB)\" was THIS GENERATOR'S OWN defect, not the audio:")
    out.append("// it emitted the WAV's bytes as array elements, so the Player streamed a byte-split string and")
    out.append("// the level match boosted it by ~87x. That rendered Singing Mountain's noise channel at rms 5.7")
    out.append("// against 300..1000 for the tonal tracks and Voice of Lavos lost the PMON modulation its")
    out.append("// sample-4 modulators feed. The samples below are signed int16 values, so the raw level is the")
    out.append("// file's own and the gain is a no-op-scale correction; the match is kept so a replaced")
    out.append("// reference cannot silence the instrument again.")
    out.append("struct StreamedNoiseInstrumentRow {")
    out.append("  const char* label;")
    out.append("  const std::uint8_t* payloadSha256;  // 32 bytes: the snapshot's resident-bank payload")
    out.append("  std::uint16_t payloadBytes;")
    out.append("  std::uint16_t loopBytes;            // the directory loop minus start, in BRR bytes")
    out.append("};")
    out.append("")
    noise_sha_bytes = bytes.fromhex(NOISE_INSTRUMENT_SHA256)
    out.append("inline constexpr std::uint8_t kStreamedNoisePayloadSha256[32] = {")
    out.append(byte_array(noise_sha_bytes, 4))
    out.append("};")
    out.append("")
    out.append("inline constexpr StreamedNoiseInstrumentRow kStreamedNoiseInstruments[] = {")
    out.append("    {\"AKAO resident SFX noise sample\", kStreamedNoisePayloadSha256, %d, %d},"
               % (NOISE_INSTRUMENT_BYTES, NOISE_INSTRUMENT_LOOP_BYTES))
    out.append("};")
    out.append("inline constexpr std::size_t kStreamedNoiseInstrumentCount =")
    out.append("    sizeof(kStreamedNoiseInstruments) / sizeof(kStreamedNoiseInstruments[0]);")
    out.append("")
    out.append("// HOW THE PLAYER STREAMS IT: one write per emulated frame (the driver's cadence, the same rate")
    out.append("// the captured resident PWM pulse writes at), cycling deterministic cuts of the reference.")
    out.append("inline constexpr double kStreamedNoiseUpdateHz = %s;" % repr(STREAM_UPDATE_HZ))
    out.append("inline constexpr std::size_t kStreamedNoiseFrameCount = %d;" % STREAM_FRAME_COUNT)
    out.append("")
    out.append("// THE REFERENCE CHARACTER: %s, mono, %d Hz, %d sample(s), signed int16 PCM." %
               (REFERENCE_WAV, int(REFERENCE_RATE_HZ), len(reference_pcm)))
    out.append("// EMITTED AS SIGNED SAMPLE VALUES, one array element per sample. (An earlier revision wrote")
    out.append("// the WAV's BYTES as array elements here, so the 'reference' the Player streamed was a")
    out.append("// byte-split string: peak 255/32767, rms 152.9, and the level match had to apply an ~87x")
    out.append("// gain. Measured 2026-10-23 on the real file: peak 30654, rms 13188.3, adjacent-step rms")
    out.append("// 2047.3 -- and the seam/loop constants below are measured on THESE samples, so the fixed")
    out.append("// array is also what makes the exported PS1/PS2 sample the user's actual recording.)")
    out.append("inline constexpr std::int16_t kStreamedNoiseReferencePcm[] = {")
    for at in range(0, len(reference_pcm), 12):
        chunk = ", ".join(str(int(value)) for value in reference_pcm[at:at + 12])
        out.append("    " + chunk + ",")
    out.append("};")
    out.append("inline constexpr std::size_t kStreamedNoiseReferenceCount =")
    out.append("    sizeof(kStreamedNoiseReferencePcm) / sizeof(kStreamedNoiseReferencePcm[0]);")
    out.append("inline constexpr double kStreamedNoiseReferenceRateHz = %s;" % repr(REFERENCE_RATE_HZ))
    out.append("")
    out.append("// =============================================================================================")
    out.append("// THE LONG LOOP POINT OF THE REFERENCE -- the PS1/PS2 export sample (the user, 2026-10-22:")
    out.append("// \"On PS1 and PS2 though it should be used as a sample that eats the aram budget. And the long")
    out.append("// loop point needs to be found if used as a sample.\")")
    out.append("//")
    out.append("// WHAT WAS MEASURED. The reference is APERIODIC noise (top autocorrelation 0.08 at lag 7429;")
    out.append("// 0.01 % of samples repeat at any candidate lag), so there is no period to find and what a")
    out.append("// listener hears at a loop seam is the WRAP STEP, not a content mismatch. Seam step ratio is")
    out.append("// |x[start] - x[end-1]| / median(|adjacent steps|), the project's docs/94 section 6E rule (a")
    out.append("// ratio >= 4 is a click). MEASURED: the recording loops onto ITSELF cleanly -- 0.662 x the")
    out.append("// median step -- so the LONGEST representable loop is also clean: start sample 0, end sample")
    out.append("// 41552 (the file's 41555 samples trimmed 3 to the 28-sample SPU-ADPCM block grid), 1484")
    out.append("// blocks. Moving the loop start forward makes the seam worse and is what the search rejected:")
    out.append("// starts 28/56/84/112 measure %s x median = CLICKS. So this is the unique longest clean"
               % "/".join("%.2f" % r for r in long_loop["worse"]))
    out.append("// loop, and that is the loop point the PS1/PS2 export sample carries. The same numbers are")
    out.append("// asserted by tests/streamed_samples.cpp from these very PCM samples.")
    out.append("inline constexpr std::size_t kStreamedNoiseLongLoopStartSample = %d;" % long_loop["start"])
    out.append("inline constexpr std::size_t kStreamedNoiseLongLoopEndSample = %d;" % long_loop["end"])
    out.append("inline constexpr std::size_t kStreamedNoiseLongLoopLengthSamples = %d;" % long_loop["length"])
    out.append("inline constexpr std::size_t kStreamedNoiseLongLoopTrimmedSamples = %d;" % long_loop["trimmed"])
    out.append("inline constexpr std::size_t kStreamedNoiseLongLoopBlocks = %d;" % long_loop["blocks"])
    out.append("inline constexpr std::size_t kStreamedNoiseLongLoopSampleBytes = %d;" % long_loop["bytes"])
    out.append("inline constexpr double kStreamedNoiseLongLoopLengthSeconds = %s;"
               % repr(round(long_loop["length"] / REFERENCE_RATE_HZ, 6)))
    out.append("inline constexpr double kStreamedNoiseLongLoopSeamStep = %s;" % repr(long_loop["seam_step"]))
    out.append("inline constexpr double kStreamedNoiseLongLoopSeamMedianRatio = %s;"
               % repr(round(long_loop["ratio_median"], 6)))
    out.append("inline constexpr double kStreamedNoiseLongLoopSeamRmsRatio = %s;"
               % repr(round(long_loop["ratio_rms"], 6)))
    out.append("inline constexpr double kStreamedNoiseLongLoopCleanLimit = %s;" % repr(LONG_LOOP_CLEAN_LIMIT))
    out.append("inline constexpr double kStreamedNoiseLongLoopClickRule = %s;" % repr(LONG_LOOP_CLICK_RULE))
    out.append("inline constexpr double kStreamedNoiseLongLoopMedianStep = %s;" % repr(round(long_loop["median_step"], 3)))
    out.append("")
    out.append("// =============================================================================================")
    out.append("// THE ZONE SAMPLES (docs/172 section 6; the user's design, verbatim: \"just sample the")
    out.append("// noise sound from ff5noise.spc at different pitches and no ADSR/echo/LFOs set etc and")
    out.append("// utilize that\"). ONE ORACLE CAPTURE -- the user's one-note fixture through spcplay")
    out.append("// (SNESAPU), never through this app's own renderer -- whose steady region repeats with a")
    out.append("// SAMPLE-STABLE loop cycle of %.3f samples (%.3f ms at 32 kHz, roughly 25x the 80-byte" % (ZONE_CYCLE_PERIOD_SAMPLES, ZONE_CYCLE_PERIOD_SAMPLES / ZONE_RATE_HZ * 1000.0))
    out.append("// directory payload the earlier builds mistook for the instrument). The cycle is cut at the")
    out.append("// seam-exact phase (measured seam step 0 -- an exact repeat) and transposed to the three")
    out.append("// zone anchors %s by PERIODIC resampling: the read index wraps the cycle, so the loop seam" % "/".join(str(k) for k in ZONE_RENDER_KEYS))
    out.append("// is the cycle's own continuation at every length, the grid trim (whole 28-sample blocks) is")
    out.append("// folded into the same read, and the residual length error is the take's own tuning -- exact,")
    out.append("// a few cents, folded into the content rather than the row's tuning fields. A down transpose")
    out.append("// STRETCHES the loop (key 33 -> a 632 ms loop of the stream divided by 16 -- the hardware's")
    out.append("// own low sound, not a whine).")
    out.append("//")
    out.append("// THE PITCH LAW: a target row whose undoed unity is V plays zone k at unity V + renderKey - %d;" % ZONE_RENDER_ROW_UNITY)
    out.append("// for the base slot row (V == %d) the unities are exactly the render keys." % ZONE_RENDER_ROW_UNITY)
    out.append("inline constexpr int kStreamedNoiseZoneRenderKeys[] = {%s};" % ", ".join(str(k) for k in ZONE_RENDER_KEYS))
    out.append("inline constexpr int kStreamedNoiseZoneRenderRowUnity = %d;" % ZONE_RENDER_ROW_UNITY)
    out.append("inline constexpr std::size_t kStreamedNoiseZoneCount = %d;" % len(ZONE_RENDER_KEYS))
    for index, loop in enumerate(zones):
        out.append("")
        out.append("// ZONE %d (render key %d): %d blocks = %d samples (%d bytes), the capture cycle "
                   "transposed to the zone anchor, grid+tuned in one periodic read"
                   % (index, loop["unity"], loop["blocks"], loop["length"], loop["bytes"]))
        out.append("inline constexpr std::int16_t kStreamedNoiseZonePcm%d[] = {" % index)
        pcm = loop["pcm"]
        for at in range(0, len(pcm), 12):
            chunk = ", ".join(str(value) for value in pcm[at:at + 12])
            out.append("    " + chunk + ",")
        out.append("};")
        out.append("inline constexpr std::size_t kStreamedNoiseZonePcmCount%d =" % index)
        out.append("    sizeof(kStreamedNoiseZonePcm%d) / sizeof(kStreamedNoiseZonePcm%d[0]);" % (index, index))
        out.append("inline constexpr std::size_t kStreamedNoiseZoneLoopStart%d = %d;" % (index, loop["start"]))
        out.append("inline constexpr std::size_t kStreamedNoiseZoneLoopEnd%d = %d;" % (index, loop["end"]))
    out.append("")
    out.append("}  // namespace akseq::codec::snes")
    out.append("")
    return "\n".join(out)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
