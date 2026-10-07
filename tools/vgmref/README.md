# `tools/vgmref` — an independent VGMTrans-derived AKAO reference

Purpose: stop measuring our decoder against itself. This directory converts a
`.minipsf` into the event stream **VGMTrans** would produce, so the two can be
diffed. Everything here is derived from VGMTrans' own source (zlib licence,
<https://github.com/vgmtrans/vgmtrans>), not from `core/`.

## Files

| file | what it is |
| --- | --- |
| `vgmref_akao.py` | port of `AkaoTrack::readEvent()`, `AkaoSeq::LoadEventMap()` (VERSION_1_0/1_1), `parseHeader`/`parseTrackPointers`, `getTempoInBPM`, and the `VGMSeq::loadTracksMain` + `SeqTrack::loadTrackMainLoop` stop rules |
| `psf.py` | MiniPSF1 reader + `_lib` chain flattener, matching `core/src/psf/psf_file.cpp`'s layout (0x08 compressed size, **0x0C crc32**, tags start at `0x10+csize` with `[TAG]`) |
| `vgmcompare.py` | runs `build/tools/psfinfo.exe --disasm` and the reference, diffs them |
| `expand_check.py` | transcribes the player's counted-loop expansion (player.cpp:257-319), applies it to our stream, and diffs that against the reference |

The fetched VGMTrans sources this port was transcribed from are kept in
`scratch/vgm_ref/` (`AkaoSeq.cpp`, `AkaoSeq.h`, `AkaoFormatVersion.h`,
`SeqTrack.cpp`, `VGMSeq.cpp`) for citation.

## Commands

```powershell
$py = "C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe"

# reference event stream, as CSV: track,index,offset,opcode,tick,category,name,key,dur,
# dur_final,delta,oplen,is_new,detail
& $py tools\vgmref\vgmcompare.py "FF7PSF\102a Opening ~ Bombing Mission.minipsf" `
      --max 4000 --out scratch\vgm

# per-track one-line verdict (first divergence, counted-loop trips, timeline deficit)
& $py tools\vgmref\vgmcompare.py "FF7PSF\110 Fighting.minipsf" --max 300000 --summary

# full detail, incl. every branch decision
& $py tools\vgmref\vgmcompare.py "FF7PSF\120 Still More Fighting.minipsf" --max 4000 --flow

# parse-difference attribution: VGMTrans' parse rules, no loop unrolling
& $py tools\vgmref\vgmcompare.py "<song>" --max 4000 --align-single-pass --summary

# every *.minipsf in one run, listing only parse-level divergences
& $py tools\vgmref\vgmcompare.py --sweep FF7PSF --max 4000 --align-single-pass

# does the player's loop expansion reproduce the reference timeline?
& $py tools\vgmref\expand_check.py "<song>" --max 4000
```

Exit code 0 = no disagreement in the compared range, 1 = divergence, 2 = tool/IO.

## What the comparison tiers mean

VGMTrans reads a sequence three times. This port models `READMODE_ADD_TO_UI`,
the pass whose event list a human compares against, and keeps that pass's
quirks:

* `0xEF` CPU-conditional jumps are **never taken on their first visit** — the
  destination is only remembered and used if the instruction is read again;
* an `0xEE` jump to an already-visited destination stops the track on the
  **second** visit, because `addLoopForever` is the call that records the event
  for that offset;
* `0xC9`/`0xCA` back-edges have **no revisit guard** in the reference at all, so
  the port bounds them (`--loop-guard`, default 4096) instead of hanging.

The report has four tiers:

| tier | question |
| --- | --- |
| T1 | does our walk read the same bytes in the same order (offset + opcode)? |
| T2 | on the aligned pairs, are key / duration / delta the same? |
| T3 | are the tick **deltas** between consecutive events the same? (loop-model independent) |
| T4 | are absolute ticks the same? (differs once the reference unrolls a counted loop) |

Because our decoder deliberately records each byte **once** while VGMTrans
re-reads a counted loop `count` times, T1/T2/T3 compare against the reference's
**first-visit** events (`is_new`, i.e. `SeqTrack::onEvent`'s return value); the
repeat visits are counted separately. `--align-single-pass` goes further: it
applies VGMTrans' parse rules but refuses to re-read loop bodies, which is this
project's model. A T1/T2 difference *there* is a parse-level bug; a difference
only in unroll mode is the loop model, not a decode error.

## Findings

All numbers below are from runs saved under `scratch/vgm/`
(`102a_summary.txt`, `102a_detail.txt`, `sweep_align2.txt`).

### Collection-wide: no structural decode divergence anywhere

`--sweep FF7PSF --align-single-pass` (90 files) reports:

* **0 T1 divergences** — for every song, our walk reads the same bytes in the
  same order (offset + opcode) as the VGMTrans-derived walk;
* **0 duration/delta mismatches** — every note/tie/rest length agrees;
* **23 of 90 files differ only in note KEY**, and all 48 of the reported key
  mismatches fit one rule exactly (checked programmatically: `ref key =
  24 + op//11`, same durations), i.e. VGMTrans' VERSION ≤ 2 drum rule.

The port itself was wrong at first on this point and the sweep caught it:
`AkaoSeq::parseTrackPointers` indexes the pointer table **packed**
(`i = 0..popcount(bits)-1`), not by set-bit number. Songs whose `track_bits` are
not the low bits (e.g. 104 `0x0FFFE0`, 221 `0x00FFFC`) came out with shifted
tracks until that was fixed. After the fix their offsets match psfinfo's
byte-for-byte, and nothing else changed.

### `102a Opening ~ Bombing Mission` — the decode is NOT the problem

`--align-single-pass`: all 16 tracks match the reference on T1/T2/T3/T4, deficit
0 on every track. With VGMTrans' real (unrolling) walk, the **first tick
disagreement is at track 16, `+0x194C` (`0xC9 LoopUntil`, count 31, tick 192)**:

```
ours +0x194C op C9 LoopUntil tick 192 count 31 -> +0x194E op A3 Volume tick 192
ref  +0x194C op C9 LOOP_UNTIL tick 192 count 31 -> +0x194E op A3 VOLUME tick 5952
```

The reference repeats the body at `+0x194B` 31 times (counter 1..30 back-jump,
then fall through), so `+0x194E` lands at tick 5952 = 192 + 30x192. Our
single-pass stream puts it at 192 — 5760 ticks early on that track alone.

Deficits are **different per track**, which is the desync:

| track | 2 | 3 | 9 | 10 | 11 | 12 | 13 | 15 | 16 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| deficit (ticks) | 3328 | 3392 | 13296 | 14832 | 17808 | 3632 | 7584 | 15648 | 5760 |

Tracks 1 and 14 carry no counted loop and never diverge. So `102a`'s event
stream is faithful; what is missing is the **repeat expansion**, which is a
playback concern (`core/src/play/player.cpp` builds note cues from the
single-pass stream and uses one loop range per sequence, not a per-track
counted-loop expansion).

### `110 Fighting` — same shape, every track

All 16 tracks diverge in unroll mode; the earliest is tick 72
(`+0x66`/`+0x1CF`, count 3), deficits 1728..5976 ticks. `--align-single-pass`
is clean on all 16.

### `120 Still More Fighting` — the one real parse difference

Tracks 8, 9, 10 differ in key even in alignment mode. VGMTrans' rule for
VERSION ≤ 2 is `key = drum ? 24 + note_byte/11 : octave*12 + note_byte/11`;
our decoder has no drum state (`core/src/codec/akao/akao_seq.cpp` sets
`e.key = octave*12 + op/11` unconditionally).

```
track 8  +0xD4A op 70: ours key 46, ref key 34   (octave 3 vs drum octave 2)
track 9  +0xE4A op 08: ours key 48, ref key 24
track 10 +0xF76 op 65: ours key 45, ref key 33
```

Playback is unaffected because the player derives the drum record from
`key % 12` (`player.cpp`, "the relative part is key % 12 and the drum key is
24 + that"), but the emitted key is not the reference's: any consumer that
treats it as an absolute key (MIDI export, piano roll, editor, a future
VGMTrans comparison) is off by the octave. 23 songs in the set are affected.

Track 4's key difference in `120` (`+0x831`, ours 72 vs ref 60) appears **only**
in unroll mode: the reference re-executes loop bodies, and the octave changes
inside them accumulate differently. Not a parse bug; the alignment run is clean.

### The player's counted-loop expansion is where the timeline actually breaks

`core/src/play/player.cpp` already expands each track's `0xC8..0xC9` loops
before measuring the song, so the single-pass decode is *meant* to be
compensated. `expand_check.py` transcribes that expansion (the `expand` lambda
at player.cpp:257-319) and applies it to psfinfo's stream, then compares the
result with the VGMTrans walk, dropping only the `0xC8/0xC9/0xF0/0xF1`
representation differences (the expansion consumes loop markers and elides the
branch it takes).

```
& $py tools\vgmref\expand_check.py "FF7PSF\102a Opening ~ Bombing Mission.minipsf" --max 4000
```

Every mismatch is the **same offset with an early tick**, and the shortfall is
exactly `(count-1) x bodyLength` of the loop just passed:

| song | track | after loop | short by | = |
| --- | --- | --- | --- | --- |
| 102a | 16 | `+0x194C` count 31 body 192 | 5760 | 30 x 192 |
| 102a | 11 | `+0x12C9` count 11 body 384 | 3840 | 10 x 384 |
| 102a | 2 | `+0x237` count 3 body 16 | 32 | 2 x 16 |
| 110 | 3 | count 2 body 1728 | 1728 | 1 x 1728 |
| 120 | 9 | count 7 body 384 | 2304 | 6 x 384 |
| 120 | 13 | count 3 body 1344 | 2688 | 2 x 1344 |

Tracks with no counted loop are `timeline identical` (102a 1, 14; 120 1, 2, 3,
5, 7, 11, 15, 16). 14/16 tracks of 102a, 16/16 of 110, 8/16 of 120 are short.

Cause: player.cpp:303-309 emits each pass with `shift + k*bodyLength` but then
does `i = j + 1; continue;` **without advancing `shift` past the loop**, so every
event after a `LoopUntil` keeps the un-expanded tick. `reach` on line 301
(`shift + count*bodyLength`) is computed and used only for the cap, which is the
value the continuation needs: `shift += reach - bodyLength` (i.e.
`+= (count - 1) * bodyLength`). Since each track has different loops, the error
differs per track, which is the desync the user reports.

That is the independent, reference-measured answer to "why is `102a` completely
broken": the decoder's event stream is faithful to VGMTrans; the playback
timeline built from it is not.




## MCP surface (`mcp_server.py`)

The converter cannot be DRIVEN - VGMTrans' Qt GUI ignores synthetic clicks and must
not be steered by moving the real cursor - so the objective's third option is used:
the harness is extended with MCP. Stdlib only, newline-delimited JSON-RPC on
stdin/stdout, and a WRAPPER: every tool calls the same function its CLI calls and
returns that CLI's stdout verbatim beside structured fields.

    python tools/vgmref/mcp_server.py          # speak MCP on stdin/stdout

Tools: `akao_reference_events`, `akao_compare`, `akao_sweep`, `akao_expand_check`.
Paths are relative to the repository root; `AKSEQ_PSFINFO` overrides our decoder
(default `build/tools/psfinfo.exe`).

`mcp_check.py` is the guard, because a wrapper that silently changes the answer is
worse than no wrapper - it drives the server over stdio and compares each tool
against the CLI it wraps (12 checks, both comparison modes):

    python tools/vgmref/mcp_check.py
    # ... MCP path says: sweep result: 0 of 90 file(s) with a parse-level divergence

One call, as an agent makes it: send `initialize`, then `notifications/initialized`,
then `tools/call` with `{"name": "akao_sweep", "arguments": {"dir": "FF7PSF"}}`.
