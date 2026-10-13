# 48 — A repeatable SNES hardware oracle, which `akseq_oracle_trace` does not have

`docs/47` §3.2 states the gap in its own words:

> `akseq_oracle_trace` … returns **nothing usable for NES or SNES imports** — there is no equivalent repeatable
> hardware trace for those (§4.5 of the mission), and this tool says so rather than returning an empty success.

**For SNES that is no longer true, and this document is the missing half.** It is written by the agent that
built and used the trace while chasing the FF5 import, and it records the two artefacts that cost that work the
most — both of which a new implementation would otherwise rediscover.

Nothing here is new code. The scripts live in `scratch/ff5/oracle/` and are deliberately scratch: they are a
recipe to fold into `akseq_oracle_trace` when that lands, not a second server to maintain.

---

## 1. The mechanism

**Mesen 2's MCP build loads a `.spc` snapshot directly.** Verified:

```
pwsh -File tools\mesen_launch.ps1 -Rom "<some.spc>" -TimeoutSeconds 150
  -> MCP READY on 127.0.0.1:12345, visible_windows=0
  -> {"rom_loaded": true, "console_type": 0, "frame_count": 472,
      "dsp_mvol": 127, "dsp_dir": 27, "dsp_envx": [122,0,0,0,89,0,0,0], "voices_sounding": 2}
```

So the oracle can be pointed at a **named song** rather than at whatever the game's attract mode happens to be
playing — which is what makes it usable as a reference at all.

### Register reads that matter

| what | call | notes |
|---|---|---|
| S-DSP register file | `read_memory` `memory_type: 23`, address 0, size 128 | **`PITCH` is `$x2/$x3` (16-bit LE), `SRCN` is `$x4`, `ENVX` is `$x9`, `KON` is `$4C`** — everything needed per voice, at one address |
| ARAM | `read_memory` `memory_type: 21`, 256 bytes per request | the driver's tables, the sequence, the sample directory |

`PITCH` is a playback-rate multiplier: `0x1000` (4096) is unity, and the sample leaves the DAC at
`32000 * pitch / 4096` Hz.

### The rules, all measured

* **One socket for the whole trace.** A second connection gets `WinError 10048` (`docs/11` §44.1). Open once,
  pipeline newline-delimited JSON down it.
* **Decimal addresses only.** A hex string is accepted and read as `0`.
* **Never call `load_rom`.** It answers `ok: true` and wedges the fork.
* **The instance stops itself.** `mesen_launch.ps1` bounds it; nothing needs killing, and killing is forbidden.

---

## 2. THE LOAD TRANSIENT — discard the first ~1000 frames

**This is the artefact that cost two rounds.** Mesen restores a `.spc`'s APU state — ARAM, the DSP register
file, the SPC700's registers — and **leaves the SNES CPU running whatever the ROM was doing.** Two consequences:

1. the DSP registers start out holding **whatever the captured moment left there, including voices mid-note**;
2. those voices **decay away** over the first second rather than belonging to the song.

Measured, and the shape is unmistakable — hits per quarter of the trace:

```
instrument 34 : first hit at FRAME 1     quarters {177, 135, 4, 16, 1}
every instrument the song plays : first hit at frame 366..1790, runs to the end
```

Instrument 34 was **never in the music**. It was a frozen voice, and two rounds were spent treating its 52..72
spread as a decoder defect. **Any trace taken from a `.spc` must discard roughly the first 1000 frames, and say
so in its output.**

The same non-atomicity shows up within the trace: the register file is read asynchronously, so a
`(srcn, pitch)` pair sampled across a program switch can pair the new sample number with the previous note's
pitch. Filtering to voice states that survive into the next sample, or to key-on rows only, is a partial
mitigation — and note that **the key-on filter is biased**, because vibrato changes the pitch between samples
and only un-vibratoed notes survive it.

---

## 2b. THE SONG CAN CHANGE UNDER THE TRACE — loading a `.spc` does not pin it

**This section was written the hard way and it invalidates a habit, not just a number.**

`mesen_launch.ps1 -Rom "104 Hurry! Hurry!.spc"` loaded that snapshot and twenty-five seconds later ARAM no
longer held that song. Measured, byte for byte, against the snapshot itself:

    $1C29  live 14 C9 E2 C3 C3 E4 05 05 6E 50 41 26
           snap E4 05 F0 01 F0 01 AF CD AF CD AF CD
    $1C8D  live F3 47 CB F3 45 CB F3 43 CB F3 41 CB
           snap E4 05 F0 01 F0 01 82 CD 82 CD 82 CD
    ... 0 of 7 tracks match

The live bytes at those addresses are **sample** data, not sequence data, and they repeat in the way BRR blocks
make a wavetable repeat. A different song had uploaded its samples over the region where song 3's sequence had
been. That is only possible because of the same fact as section 2: **a `.spc` restores the APU state and leaves
**the SNES CPU running**, so the ROM keeps issuing driver commands and starting songs is one of them.

THE TRANSIENT AND THIS ARE THE SAME BUG AT TWO SCALES. The transient contaminates the first second with voices
that belong to no song; this can replace the entire song at any moment, at any point in a trace.

**AND THERE IS NO WAY TO FREEZE IT.** Measured against the MCP:

    pause        -> invalid command
    resume       -> invalid command
    reset        -> invalid command
    step         -> invalid command
    list_methods -> invalid command
    get_state    -> ok, and it reports mode "free_running" and the CPU's pc

So a trace cannot be made safe by pausing the machine. It has to be made safe by **checking**, which is cheap:
verify the song's identity by its DATA at the start of a trace and again at the end, and throw the window away if
it changed. `identify_song.py` does exactly that — it compares the bytes at the song's track starts against the
snapshot, because those are data and do not move while the song plays, unlike the driver's track POINTERS,
which a first version of the check compared and which therefore reported "different song" for a song simply in
progress. **A pointer is a position; identity has to come from content.**

WHAT THIS MEANS FOR NUMBERS ALREADY TAKEN. A trace is only usable as "the cartridge playing song N" if the song
did not change underneath it, and the earlier rounds did not check. What argues that they were measuring song 3
for their windows: the instrument set they observed is exactly the set that song can reach — {32, 33, 36, 39,
40, 41} from the starting instruments plus {37, 38} and {34} from program changes — and a stray song would not
produce that set. What does NOT argue for it is any check, because there was none. **Short windows taken early
are the ones to trust; the long ones carry this uncertainty and should be re-taken with a guard.**

## 2c. TWO DATA-QUALITY TRAPS IN THE TRACE ITSELF, both found by trying to remove a guess

Section 2 filtered the load transient with a CONSTANT -- first 1000 frames, then 1400 -- and a constant that has
already been wrong once is not a method. The obvious principle is available: **a frozen voice decays and is never
re-keyed, while a note the song plays is KEYED ON, so the trace's own key-on records should say where the music
starts, with no number to choose.** It does not work, and the two reasons are worth recording because both are
properties of the RECORDING rather than of the cartridge.

**TRAP 1: `kon` IS A SAMPLED BOOLEAN, NOT A KEY-ON EVENT.** The tracer recorded `1` whenever the `$4C` register
happened to read non-zero at the moment it sampled. The S-DSP CLEARS `$4C` once the key-on is latched, so catching
it is luck -- this trace has 23 of them across 6400 rows, which is what the sampler caught and not what the song
played. **A field that is true when a condition is observed and false when it is merely missed cannot detect the
condition.** Recording the register is not the same as recording the event.

**TRAP 2: THE ROWS ARE NOT SORTED BY FRAME.** The trace covers frames 1..2896 in a scrambled order -- the first
row is frame 402, and there are rows at frame 46, 205 and 546 further down. Any analysis that assumes "the first
matching row is the earliest" is therefore wrong, and the first attempt at the key-on filter fell straight into
it: it read the first key-on as frame 46, INSIDE the transient, and produced a 24-per-cent mismatch that was
pure contamination rather than a finding.

**WHAT SURVIVES.** Section 2's empirical cutoff stands, and so does the round-19 result measured with it -- 8 of
10 instruments exact and 3 per cent of keys missing -- because that filter compares `frame` VALUES and does not
care what order the rows arrived in. The lesson is narrower than "the trace is bad": **a filter over a field is
safe, a filter over a position is not, and a flag is only a flag if missing the event cannot clear it.**

**WHAT A FUTURE TRACER MUST DO**: read `$4C` in a burst tight enough that a set bit cannot be missed between
samples, or better, record the key-on from the DRIVER's side, where it is an instruction rather than a register
state. And SORT the rows by frame before writing them, so no later analysis has to know.

## 3. THE TWO DECODE PATHS — say which one you measured

The application imports through `buildFf5SpcFromRom`, which synthesises an ARAM image from the cartridge. A
trace naturally decodes a `.spc`. **They disagree.**

For "104 Hurry! Hurry!", 5 of 8 tracks differ — **same start addresses, same bytes** (zero differences over
track 0's first 96), same decoder, different output:

```
track 7 : ROM path keys 74, 81        snapshot path keys 72..190
          cartridge says 74 and 81 -> the ROM path is right HERE
```

The cause is the jump base. `$FA`/`$F9` carry a destination relative to a 16-bit base the driver keeps at
`dp $06/$07`, and the walk reads that pair from whichever image it was handed. In a snapshot it is the driver's
**runtime** value (`$775B` for that song); in the synthesised image it is whatever the ROM holds there, which is
not a runtime base at all. The walk tries both readings and keeps the one landing on real data, so a different
base takes a different branch through identical bytes.

**A trace must therefore compare against the path the product uses, and say which it used.** Neither path is
right everywhere: on instrument 32 the snapshot's keys covered the cartridge better than the ROM's.

---

## 4. What the trace found, as a worked example

Comparing the cartridge against the **ROM path**, transient discarded, for that song:

```
instruments exact: 6 of 10   (33, 36, 37, 38, 39, 41)
cartridge keys missing: 8 of 70 = 11%
```

and by count rather than by presence — which is a much stronger statement:

```
srcn 37 : 53 hits, all key 69        srcn 41 : 6 hits, all key 69
srcn 38 : 20 hits, all key 69        srcn 35 : 3 hits, all key 69
```

Three findings came out of that table and none of them from reading code:

* **the percussion rule** — a drum program sounds at `60 + noteIndex`, not through the octave. The cartridge
  playing a single key per drum is what showed it, and the fix (`2fe20ab`) corrected notes the user had reported
  as "wrong octaves";
* **srcn 35 is not in the music** — the song can only reach ten instruments and 35 is not one of them; three
  sporadic hits against 20..193 for every real instrument is a sound effect triggered by the still-running ROM;
* **the tuning base** — a wrong `unity` would smear a single-key drum across several keys. It does not, which is
  an independent confirmation of `unity = 69 - t` that does not depend on our own output.

---

## 4b. WHAT POLLING CANNOT MEASURE: note timing

Defect 3 of the FF5 objective is "note TIMING, track assignment and order must match the cartridge". Pitch has
been measured exhaustively against the cartridge; timing has not been measured at all, and this is why.

**The MCP answers about eighty times a second. The SNES advances sixty frames a second.** A fast burst therefore
samples roughly twice per frame -- measured: a 1500-sample burst with no delay covered 15 frames. That is enough
to see a note that lasts, and NOT enough to count notes that come and go.

The consequence, measured rather than argued: a first pass counted **3.65 note onsets per second** for
"Hurry! Hurry!", which across eight voices is one note every 2.2 seconds per voice. That is not what that song
does; it is what the sampler can see. **The number is an undersample, not a tempo**, and building a tempo
conclusion on it would have been exactly the error this document exists to prevent.

### 4b-i. THREE ATTEMPTS TO MEASURE TIMING BY POLLING, AND ALL THREE FAILED

Each is worth recording, because together they say the limit is the METHOD and not the cleverness of the
filter. Timing is the last unmeasured half of defect 3, so "we tried three ways" is the honest state.

**1. COUNT ENVELOPES LEAVING SILENCE (round 16).** A note onset is envx going from 0 to non-zero. Measured:
**3.65 onsets/s**, which across eight voices is one note every 2.2 seconds per voice -- not what "Hurry! Hurry!"
does. It is what the sampler can see.

**2. TRUST THE KEY-ON FLAG (section 2c).** Impossible: `kon` is a sampled boolean, true when `$4C` happened to
be caught before the DSP cleared it -- 23 times in 6400 rows.

**3. DETECT ENVELOPE RISES (this round).** The principled version: a frozen voice DECAYS and only ever falls,
while a real note is keyed on and RISES, so a rise should be an onset with no flag and no cutoff. Measured:
**9.89 onsets/s**, and two things wrong with it. The gaps histogram is dominated by ZERO -- 159 onsets share a
frame with another voice -- because the sampler resolves about two samples per frame and the note grid is finer
than that. And voice 4 shows rises beginning at FRAME 4, inside the transient, so a frozen or re-keyed voice
produces rises too and the direction test is not sufficient on its own.

**WHAT THE THREE NUMBERS DO AND DO NOT SAY.** 3.65/s and 9.89/s are both UNDERCOUNTS of the same quantity, so
their ratio is meaningless and neither can be compared with our decode's ~56 notes/s across eight voices. **The
gap between 9.89 and 56 is not evidence of a tempo error** -- it is the difference between a sampler and a
sequence. Reporting it as a defect would be the exact fabricated finding this document exists to prevent, and it
is named here so a later round does not mistake it for one.

**THE METHOD IS THE LIMIT.** The MCP answers about eighty times a second and the SNES runs sixty frames a
second, so a poll cannot see every event; no filter recovers events that were never sampled. Timing needs the
events RECORDED rather than sampled -- which is a frame-stamped key-on log, or a driver-side trace where a key-on
is an instruction rather than a register state.

**What timing needs is a FRAME-STAMPED key-on log**, which is what `akseq_spu_log` in `docs/47` provides -- a key
on is a register write carrying a frame, not a state to be sampled. Until that exists, the honest position is
that the timing half of defect 3 is UNMEASURED.

### What CAN be measured without hardware, and was

* **ORDER**: every track's notes are non-decreasing in tick. Measured for "Hurry! Hurry!": **zero inversions**
  across all eight tracks. An inversion would mean the walk took a branch that reordered the music.
* **TRACK ASSIGNMENT**: the driver keeps `dp $5C + 2t` per track, whose second byte is that track's starting
  instrument, so the image states the assignment outright. Seven of eight tracks start their first note on
  exactly that instrument.

**AND THE EIGHTH IS NOT A DEFECT, which is worth recording because it looked like one.** Track 5's record says
instrument 38 and its first note carries 37. Its stream begins:

    $1DE6  EA 25 8F ...

`EA` is the program change, so the track switches to 37 BEFORE it sounds anything -- 38 is a default it never
uses. **A check that demanded "first note == the `$5C` value" would fail here on correct behaviour**, so no
such assertion was written. The probe prints the count as "tracks whose first note contradicts the driver's
own starting instrument: 1" and the byte-level reason is recorded HERE, where it cannot be mistaken for a
defect the next time someone reads the number.

## 5. Limits, stated before anyone builds on it

* **It measures the game's driver, not our model.** Disagreement is a finding about us, not about the trace.
* **The ROM is still running.** It can inject sound effects and, in principle, driver commands. Discarding the
  transient removes the frozen voices but not that possibility; instrument counts are the tell.
* **`PITCH` needs the note to mean anything.** A register value is only interpretable beside the key that
  produced it, and the note can only come from the sequence — so a per-voice trace of `SRCN` and `KON` **with
  their ticks** is the instrument to build next, not another aggregate.
* **A `.spc` is a snapshot of a moment**, so a trace covers a slice of the song, not the song. Set comparisons
  must therefore be a subsumption question ("is every key the cartridge played among ours"), never an equality.

---

## 6. The scripts this describes

| file | what it does |
|---|---|
| `scratch/ff5/oracle/dsp_timeline.py` | samples the DSP register file and logs `(frame, voice, srcn, pitch, envx, kon)` to JSON |
| `scratch/ff5/oracle/capture_instant.py` | one instant of ARAM + DSP registers, saved together |
| `scratch/ff5/oracle/wrap_spc.py` | wraps a captured ARAM + DSP pair into a `.spc` the project's own decoder can read |
| `scratch/ff5/oracle/compare_keys.py`, `which_base.py`, `rom_path_compare.py` | the comparisons, each stating which path it measured |
| `scratch/ff5/tempo/probe_two_paths.cpp` | the only thing in the tree that decodes **both** images and reports how they differ |

They are scratch on purpose. When `akseq_oracle_trace` grows a SNES arm, these are the recipe — and §2 and §3
are the two things it must do that an obvious implementation will not.
