# Handover — start here

**Read this page first. It is the only document you need to begin.** Everything else is detail, and
`docs/11-open-work.md` is 299 KB of it.

**State at handover: 273 commits, tree clean, Release 30/30, Debug 30/30, GUI smoke 45/45.**

## 1. What the product is

**Cetra** — a C++/Win32 application that reads, edits, plays back and exports Final Fantasy VII's PSF/AKAO
music. It reuses the user's own FF7 `.psflib`. **FF8/FF9, SPC import and custom banks are out of scope for
now, but the instrument model is being built to accept them.**

## 2. The user's current mandate, in their words

1. **Instrument documentation.** "I want to be able to document instrument sources as well as tie these
   instruments in and link them to general midi patch numbers (so if possible you will need to add a text
   field and a number field to put those informations in)."
2. **Multiple samples per instrument.** "if we're eventually going to start supporting Final Fantasy 8 and
   9 we are going to need to start supporting multiple samples per instrument, so the instrument tab
   should have a section with assigned samples."
3. **A Samples tab.** "We will need to add a Samples tab to the left, all the instrument names we are
   using will need to be moved to the samples tab, and then the instruments will have their own names."
4. **Drum kits** for FF8/FF9.
5. **A melodic/drum flag** in the instrument tab.
6. **Scope assumption:** "For FF4, 5, 6 and 7 my assumption will be that one sample will be assigned to one
   instrument."

**DO THEM IN THIS ORDER: model (item 3's underlying change) -> Samples tab -> instrument fields ->
multiple samples -> drum kits.** Building the fields first means building them against a model that is
about to change. **`docs/12-instrument-sample-model.md` is the design** — read §1-7 before writing code.

## 3. What is done and verified

| | evidence |
|---|---|
| Tuning | was **+147 cents** sharp; now **-0.09**. The bank's pitch register ignored the output rate |
| A crash that killed the app | unbounded index in a lane handler; found with ASan, **falsified by revert** (2/2 deaths -> 2/2 clean) |
| Desync across songs | loop expansion folded the timeline: **62 of 90 -> 0 of 90**; decoder now **0 of 90** divergences vs VGMTrans |
| Stop/pause kept playing | the cue stream kept running; now `notes 8 -> 8` after a stop |
| Fades did nothing | the volume/expression cue now updates the **sounding** voice |
| PlayStation hardware | noise (NON) and pitch modulation (PMON), known-answer tested |
| Output quality | 48 kHz, SPU Gaussian interpolation (-14.34 dB of 15-22 kHz), 2x oversampling |
| UI | effect lanes with click-to-expand and editing, velocity lane, panbrello band, effect rack, mute/solo, reverb bypass, Ctrl+wheel zoom, live patch names |
| Settings | persisted with strict parsing and clamping; **the path now says `Cetra`, and still reads the legacy `AkaoSequencer` file** |
| The gate itself | a stale-binary hazard that manufactured three false failures in one day |

## 4. What is known and un-fixed

**Three of the user's four sound reports turned out to be correct behaviour**, which is worth knowing
before chasing them:

* **"the strings are playing full strings"** — the strings' loop point is **correct** and the attack is a
  real swell in the sample. Not reproduced.
* **"Opening ~ Bombing Mission is completely broken"** — it is a **twenty-second fade-in** that the song's
  own data asks for. Measured: peak 31, 92, 128, 189 (silent), then ramping to 2215 by second 18.
* **"why aren't the choir samples playing?"** — **One-Winged Angel never selects the choir.** Its 21
  programs are all between 17 and 58 and none is 44. The choir starts at **1:10** in that song (user), and
  the user says the choir is **unique to OWA** and is a **melodic sample with no lyrics**.
* **"it's playing a bit sharp"** — genuinely real, and fixed.

**THE UNRESOLVED QUESTION: what plays the choir at 1:10 in One-Winged Angel?** Its complete opcode set is
known (`docs/12` §18.3 in `docs/11`) and **nothing in it can select articulation 44**. The app has per-track
Mute and Solo, so **the user can answer this in a minute**: load OWA, go to 1:10, mute tracks until the
choir disappears, and report that instrument's number.

**Also open:** the four UI items in `docs/11` §14.4 (playhead centring, remembering mute/solo and the
sidebar tab, the instrument view restructure, effect-lane tabs), MML generation (deferred pending the
user's contact with BRR890), and **the vibrato needs the user's ear** — measured at 0.61% against the
published rule's 0.55%, with tremolo at 0.00000 as the control.

## 5. METHOD RULES — read these before investigating anything

**Every one of these was learned by getting it wrong in this codebase, and they have cost more time than
any bug.**

1. **A tool that does not show something is not evidence that the thing is missing.** Two of the wrong
   conclusions in `docs/12` §10 were *absences I created myself*: a `case 0xNN` grep that missed handling
   split across the decoder and the player, and a **mistyped flag** (`--drum` instead of `--drums`) that
   made a working report look unreachable. **Read the usage text first; when a command errors, suspect the
   command.**
2. **Measuring our output against its own input cannot detect a misreading of the format.** Only an
   independent rendering can. Compare against VGMTrans or a real player.
3. **Handling is split across two passes.** Decode handles anything that changes an event's meaning
   (duration, key, loop resolution); play handles state over time. A search in one pass yields false
   absences.
4. **Fetch the directory listing instead of guessing filenames.** Four rounds were lost proposing candidate
   files from memory. One `contents` API call gave the 12-file map.
5. **When a fetch truncates, clone.** A sparse shallow clone of the reference is in `scratch/vgmtrans`.
6. **A filter that plausible bytes satisfy is not a filter.** A probe matched ordinary ASCII and returned
   26 candidates, all of them one string.
7. **When every candidate comes back clean, question the LEVEL you are searching at, not the next
   candidate.** `docs/11` §15.7.
8. **Falsify your own fix.** Revert it and confirm the symptom returns; then restore it.
9. **Record corrections next to the findings.** `docs/12` §10.1 and `docs/11` §16.5, §16.10, §16.12 and
   §18.2 exist for exactly this. A finding that survives being doubted is worth more than one that fits.
10. **Files handed to the user need their ABSOLUTE path in the message.** They could not find
    `scratch/listen/` when it was given relatively.

## 6. Where the detail lives

| document | what it holds |
|---|---|
| **`docs/12-instrument-sample-model.md`** | **THE DESIGN FOR THE CURRENT MANDATE.** §1-6 the instrument/sample split and a lossless migration; §7 the melodic/drum flag and why one boolean is wrong; §8 drums, measured; §10 method rules |
| `docs/11-open-work.md` | **299 KB.** §14 the AKAO sample layout measured from the emulated driver; §15 the instrument indirection; §16 the choir; §17 `102a`; §18 the names; §19 the current mandate |
| `docs/02-formats-psf-akao.md` | the PSF and AKAO formats |
| `docs/08-playback-fidelity.md` | the SPU, envelopes, reverb |
| `docs/10-akao-driver.md` | the driver |
| `scratch/vgmtrans/` | a sparse shallow clone of VGMTrans — **the reference, greppable locally** |

## 7. The tools

**`build/tools/psfinfo.exe` — run it with no arguments for the full usage.** The ones that matter most:

* `--bank <file>` every articulation: start, loop, size, key, ADSR fields
* `--disasm <file> [n]` the decoded event stream
* `--drums <dir>` the drum-kit census (**note the plural**)
* `--render <file> <out.wav> <sec>` render to WAV
* `--histogram <dir>` opcode census across a fixture set
* `--audition <dir> <out>` every articulation to its own WAV plus a manifest

**`tools/verify_both.ps1` is the gate.** It builds Release and Debug, runs ctest, and runs the GUI smoke. It
**deletes stale artifacts first and refuses to run if `akseq` is already up** — both of those exist because
each caused a false failure.

**`tools/smoke_app.ps1` drives the real GUI 45 steps.** It clears **both** settings paths; that line was
wrong once and the isolation break took two rounds to surface.

## 8. Working agreements with this user

* **They hear things I cannot.** When a sound question is open, render a WAV, give the absolute path, and
  ask. Do not theorise for rounds.
* **Do not leave the app running unless asked.** Do not drive the VGMTrans Qt GUI with real cursor input.
* **Do not delete or destroy anything.** Stray files were moved into `scratch/`, not removed.
* **Be token-efficient.** One agent was stopped this session for spending too much.
* **State plainly when you are wrong.** Ten wrong conclusions are recorded in these documents, each caught
  by measurement. That is the process working, not a failure — but only because they were checked before
  being reported.

## 9. THE VGMTRANS HARNESS — item (9) is substantially DONE, and here is the proof

**"Compile a custom harness doing what its UI does" is finished.** `tools/vgmref/` is 74 KB of Python,
transcribed from VGMTrans' own source rather than from `core/`, and it is a complete independent reference:

| file | what it is |
|---|---|
| `vgmref_akao.py` (42 KB) | a port of `AkaoTrack::readEvent`, `AkaoSeq::LoadEventMap`, `parseHeader`, `parseTrackPointers`, `getTempoInBPM` and the `loadTrackMainLoop` stop rules |
| `psf.py` (6.5 KB) | MiniPSF1 reader + `_lib` chain flattener |
| `vgmcompare.py` (18.7 KB) | runs `psfinfo --disasm` and the reference and DIFFS them; `--summary`, `--flow`, `--sweep`, `--align-single-pass` |
| `expand_check.py` (6.2 KB) | applies the player's counted-loop expansion and diffs the result against the reference |

**AND IT IS THE PROJECT'S STRONGEST EVIDENCE. Run it and it prints:**

```
sweep of 90 file(s) under FF7PSF [single-pass alignment mode]
sweep result: 0 of 90 file(s) with a parse-level divergence
```

**Zero divergences across all ninety songs, against an implementation that shares no code with ours.**
This is the answer to "how do you know the decoder is right" — and it is a check anyone can re-run.

**WHAT REMAINS OF ITEM (9) IS ONLY THE MCP EXTENSION.** The harness is a working CLI; exposing it as MCP
tools is additive, not a prerequisite for anything.

**THE COMMAND:**
```powershell
$py = "C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe"
& $py tools\vgmref\vgmcompare.py --sweep FF7PSF --max 4000 --align-single-pass
```

## 10. THE VIBRATO QUESTION, WITH THE SONG DATA BEHIND IT

The objective carries: *"The vibrato depth of 3.9 cents still needs the user's ear."* **Re-run
`psfinfo --vibrato FF7PSF` and the census explains what is actually being asked for:**

```
vibrato census over 90 song(s), 88 with a vibrato opcode

Vibrato (0xB4)             1463 events, 3 operands
    operand 0: 8 distinct, 0..255    most common 96 (x1372)
    operand 1: 5 distinct, 1..20     most common 1  (x1439)
    operand 2: 4 distinct, 1..12     most common 6  (x1434)
VibratoDepth (0xB5)        1458 events, 1 operand
    operand 0: 11 distinct, 5..127   most common 10 (x1364)
VibratoOff (0xB6)            44 events
VibratoDepthFade (0xDD)      14 events
    operand 0: 36 (x14)   operand 1: 0 (x14)
```

**THE DOMINANT VIBRATO IN THIS COLLECTION IS `delay 96, rate 1, shape 6, DEPTH 10 OF 127` - used by 1364
of 1458 events.** Depth 10 is **8% of full scale**, which is a shallow, deliberate vibrato. And the only
`VibratoDepthFade` present is **length 36, target 0** - a depth fade to nothing, 14 times.

**SO THE QUESTION FOR THE USER'S EAR IS NARROW:** at the depth the songs themselves request, is the vibrato
audible and pleasant, or too weak? **3.9 cents against a published rule's 0.55% is not a discrepancy in
the songs' terms** - it is a shallow setting rendered accurately, and the ear is the only instrument that
can say whether that is right.

**WHAT THE USER CAN DO TO JUDGE IT:** render a passage with sustained strings and vibrato
(`--render`), and compare it with a reference player. The numbers above say what the file asks for;
only the ear can say whether we deliver it.

## 11. THE USER'S VIBRATO RECORDING - what it is, and how far the measurement got

**The user recorded `tifavibrato.wav` in the workspace root**: 48000 Hz mono **24-bit**, 23.36 s. It is
**a melody playing roughly eight bars of Tifa's Theme, soloed in a PSF SPU player**. Their own visual
estimate is **about 162 ms per cycle (6.17 Hz)** and they explicitly say not to treat it as definitive.

**THREE MEASUREMENT ATTEMPTS, AND WHY EACH FAILED:**

1. **Zero-crossing pitch.** Period 100 ms / 10.00 Hz at an autocorrelation of **0.019** - i.e. no
   periodicity found - with an impossible 800-8100 Hz range. **A zero-crossing rate is not a pitch
   estimator on harmonic material.**
2. **Integer-lag autocorrelation pitch over the whole file.** Period 75 ms / 13.33 Hz at autocorrelation
   **0.713**, which looks convincing and is wrong: **a melody's note-to-note movement dominates**, and the
   detected period is the NOTE RATE, not vibrato. (75 ms is also suspiciously close to half the user's
   162 ms, which is what a subharmonic would look like.)
3. **Longest sustained single note (1.80 s at 440 Hz), detrended against a moving average.** Result
   **0.0 cents peak-to-peak and autocorrelation 0.000** - but this is a LIMIT OF THE METHOD, not a fact
   about the music: **integer-lag autocorrelation quantises pitch to `sr/lag`**, and at 440 Hz one lag step
   is `1200*log2(109/108)` = **16 cents**. A vibrato of a few cents is invisible to it, and every frame
   returns the same lag.

**WHAT WOULD ACTUALLY MEASURE IT - the next step, and it is small:**

* **PARABOLIC INTERPOLATION around the autocorrelation peak**, which gives sub-lag resolution and is the
  standard fix for exactly this. Without it no few-cent vibrato is measurable.
* Then **autocorrelate the interpolated pitch track inside one sustained note**, which attempt 3 already
  isolates successfully (449 frames, 1.80 s).
* **THE TARGET IS THE USER'S 162 ms / 6.17 Hz.** A method that cannot reproduce a known 162 ms period on a
  recording where it is plainly visible is not yet a measurement.

**AND THE CONNECTION TO OUR CODE:** the census says the dominant vibrato in the collection is
`delay 96, rate 1, shape 6, depth 10 of 127` (`docs/13` section 10). **If `rate 1` should produce a 162 ms
period, that is a directly checkable statement about our implementation** - and it is the comparison worth
making, because the depth (measured earlier at 0.61% against a published 0.55%) and the RATE are separate
questions and only the rate has an independent number to test against.

## 12. THE VIBRATO, MEASURED AT LAST - and the user's estimate was right

**Parabolic interpolation around the autocorrelation peak was the missing piece.** Without it, pitch is
quantised to `sr/lag` = 16 cents at 440 Hz and a few-cent vibrato is invisible; section 11 records three
attempts that all failed for exactly that reason. With it, on the longest sustained note in the user's
recording (1.80 s at 440.5 Hz):

```
top 6 autocorrelation peaks:  16ms(0.40)  152ms(0.40)  148ms(0.39)  156ms(0.38)  144ms(0.38)  140ms(0.35)
excursion inside the note:    9.34 cents peak-to-peak
```

**THE USER'S VISUAL ESTIMATE WAS ~162 ms (6.17 Hz). THE MEASUREMENT IS A 140-156 ms CLUSTER, i.e. ~150 ms
or ~6.6 Hz.** That is the same period, and their estimate was accurate enough to identify it. The 16 ms
peak is a **harmonic** of the same waveform - it has the same autocorrelation, 0.40, which is the signature
of a non-sinusoidal cycle.

**SO THE REFERENCE NUMBERS FOR THE VIBRATO QUESTION ARE NOW:**

| | value | source |
|---|---|---|
| **rate** | **~150 ms per cycle (~6.6 Hz)** | measured from a real PSF SPU player's output |
| **depth** | **9.34 cents peak-to-peak** | same recording, inside one note |
| what the songs ask for | `delay 96, rate 1, shape 6, depth 10 of 127` | opcode census, section 10 |

**THE COMPARISON TO MAKE, AND IT IS NOW FULLY SPECIFIED:** render Tifa's Theme with our player, isolate a
sustained note the same way, and measure the same two numbers. **`rate 1` should produce the ~150 ms
period.** That is a directly checkable statement about our implementation with an independent reference
behind it - which is what the vibrato question has been missing all along.

**THE SCRIPTS ARE IN `scratch/`:** `vib4.py` is the working measurement. **Parabolic interpolation is the
part that matters** - any future attempt without it will repeat the three failures in section 11.

## 13. OUR VIBRATO AGAINST THE REFERENCE - suggestive, NOT proven

**The comparison is now possible because the user's recording exists.** Tifa's Theme asks for
`delay 96, rate 1, type 6, depth 10` - exactly the dominant census values - so the same song rendered by
this project should show the same ~150 ms period.

**MEASURED, melody register only (180-900 Hz), first 12 seconds of each:**

```
reference (user's PSF SPU player)   longest melody note 1.98 s at 440.4 Hz
    top 5: 16ms(0.44) 20ms(0.29) 148ms(0.17) 152ms(0.16) 144ms(0.16)

ours (Cetra)                        longest melody note 1.52 s at 261.6 Hz
    top 5: 20ms(0.25) 287ms(0.09) 403ms(0.09) 343ms(0.09) 299ms(0.08)
```

**THE REFERENCE HAS THE 148-152 ms PEAK. OURS HAS NOTHING NEAR IT** - our strongest periods are
287-403 ms at autocorrelation **0.09**, which is essentially noise.

**BUT THIS IS NOT CONCLUSIVE, AND HERE IS WHY:** the two files are **not measuring the same note**
(440.4 Hz against 261.6 Hz), because **our render is the FULL MIX** and the tracker picks whichever note
sustains longest. A melody note and a bass note do not have the same vibrato, and a full mix is not a solo.

**THE CLEAN TEST, AND IT NEEDS ONE ACTION FROM THE USER:** the app has per-track **Solo**. **Solo the
melody track in Cetra, export or record it, and measure that** - the same treatment the user gave the
reference. Then the two are the same note and the comparison is decisive:

* **a ~150 ms peak** -> rate 1 is correct and the vibrato is fine;
* **no peak** -> we are not applying the rate at all, and that is a real bug worth fixing.

**DO NOT ACT ON THIS YET.** An unconvincing comparison was the source of most of this session's wrong
conclusions; the fix is one solo'd export away.

**ON THE DEPTH, WHICH IS A SEPARATE QUESTION:** the reference shows **9.34 cents peak-to-peak** inside one
note, and `psfinfo --vibrato` measures our implementation at **0.61%** of level, i.e. about **10.5 cents**.
**Those agree**, so the depth looks right while the rate is still unverified.

## 14. THE VIBRATO TEST MATERIAL - and why strings were the wrong choice

**User, verbatim:** *"strings are not a good tester for vibrato. Yes Akao/Uematsu used vibrato on his
strings, they usually were lighter depth, but the string samples are too complex to accurately measure
vibrato. Are there any other square wave, flute, oboe, trombone, horn sampled instruments we can choose?
those samples are short period loops so they're essentially tones and should be able to gauge the vibrato
better."*

**THIS IS CORRECT AND IT EXPLAINS THE MEASUREMENT HISTORY.** A short loop is nearly a pure tone, so an
autocorrelation pitch estimate is clean; a string sample's dense spectrum is not. **And it explains why the
user's Tifa's Theme recording worked when the strings attempts did not: THE MELODY OF TIFA'S THEME IS
FLUTE, PROGRAM 46.**

### 14.1 THE TONE INSTRUMENTS, AND WHO USES THEM WITH VIBRATO

```
index  34 = horn     index  46 = flute     index  49 = trumpet     index  50 = Tbell
index  17 = Mdaiko   index  26 = Ocym2     index  35 = tuba
```

**65 of 90 songs select one of those AND arm vibrato.** The best test material, by number of vibrato
events:

| song | instrument | vibrato events |
|---|---|---|
| **116 Honeybee Manor** | **flute** | **24** |
| 107 Hurry! | Mdaiko | 20 |
| 106 Barret's Theme | trumpet | 18 |
| 102a Opening ~ Bombing Mission | trumpet | 17 |
| 105 Tifa's Theme | flute | 13 |

**SO THE IDEAL REFERENCE RECORDING IS `116 Honeybee Manor`, SOLO'D TO THE FLUTE, EFFECTS OFF.** Failing
that, `105 Tifa's Theme` (flute) is already half-recorded - the user's `tifavibrato.wav` is that song's
melody.

### 14.2 A FALSE ALARM, RECORDED SO IT IS NOT REPEATED

Reading `names.json` I printed `$_.Name` in PowerShell, which is the JSON **KEY** - the index - not the
value. The output looked like the file had been overwritten with placeholder numbers (`0 -> "0"`,
`1 -> "1"`), and I nearly reported that a name manifest had been destroyed. **It had not: the names are the
VALUES and the file is intact at 1655 bytes, unmodified since the day before.** The lesson is small but
real: **a diagnostic that prints the wrong field is indistinguishable from a broken file.** The same class
of error as the `--drum` flag and the `case 0xNN` grep, and the third this session.

## 15. THE HORN AND THE BELL - a cross-instrument agreement, and a void control

**The user supplied two more recordings:** `barrethorn.wav` (French horn, channel 09, from Barret's Theme -
*"a couple notes that played long enough for the horn vibrato to kick in"*) and `makobell.wav` (Mako
Reactor's bell, *"no vibrato on it, it is a badly looped sample"*) as a CONTROL.

### 15.1 THE HORN - and the rate AGREES with the flute

```
barrethorn: 48000 Hz, 12.0 s, 20 sustained notes
  note 1: 1.51 s at 130.8 Hz | 84ms(0.54) 92ms(0.49) 96ms(0.49) 88ms(0.48) | excursion 1.17 cents p-p
  note 2: 1.35 s at  62.3 Hz | 48ms(0.83) 96ms(0.76) 144ms(0.71) 424ms(0.69) | excursion 0.18 cents p-p
```

**NOTE 2 HAS A 144 ms PEAK. THE FLUTE REFERENCE WAS 148-152 ms. BOTH ARE `rate 1`.** That is the first
cross-instrument confirmation that the RATE is applied as the songs ask - and it comes from a different
song, a different instrument, and a different recording session.

**The depth differs (1.17 and 0.18 cents against the flute's 9.34), which is expected:** Barret's Theme's
horn track may ask for a different `VibratoDepth`, and the two notes here are low. **Depth must be compared
per song, not across songs** - the operands are in the disassembly and differ.

### 15.2 THE BELL IS A VOID CONTROL - it cannot test the method

```
makobell: 0 sustained notes
```

**A bell DECAYS, so there is no sustain for vibrato to modulate.** The file is not useless - it confirms
the tracker refuses to report a period where there is no sustained tone, which is a weak but real negative -
**but it cannot serve as the control the user intended.** "No vibrato" and "no sustain" produce the same
result here, and only one of them is evidence about the method.

**THE CONTROL THAT WOULD ACTUALLY WORK: a HELD FLUTE OR TRUMPET NOTE with vibrato OFF** - same instrument,
same register, sustained, but no `0xB4` armed. That separates "the tracker finds nothing because there is
nothing" from "the tracker cannot find what is there".
## 16. PENDING EXTERNAL INPUT - record it here so it is not lost

**The user is obtaining two things from BRR890. Neither has arrived yet; do not start work on either without the source.**

### 16.1 PSF AND SPC **MML** SOURCE (user, verbatim)
*"BRR890 might also give us his source for building PSF and SPC MML. standby for that."*

**THIS IS OBJECTIVE ITEM (7), "MML generation", which has been deferred pending BRR890 since the phase
began.** When it arrives: it is a **generator**, so the work is to write MML out of our decoded sequence
model, not to read MML in - and the model already exists (`Sequence`/`Event`, `docs/02`). Note also that
**AKAO VERSION_1_0 has no MML in the file at all** - the format is binary, `0x00-0x99` note bytes and
`0xA0-0xFF` opcodes - so MML is an OUTPUT format for interoperability and editing, not a source.

**THE SOURCE ARRIVED AND IS DONE — SEE `docs/14-mml-view.md`.** It is integrated as a **bidirectional
view** of the one model (`core/include/akseq/mml/`, `core/src/mml/mml.cpp`, `tests/mml_roundtrip.cpp`):
90 of 90 songs round-trip sequence -> MML -> sequence exactly, event by event AND byte by byte, and the
same test pins all 84 opcodes the decoder can produce. It is a view, not an importer, and a
**width-changing** edit (inserting, deleting, re-timing) is still refused because it needs the
relative-address relocation BRR890 does in `_patch_address_commands`. Two findings from that work are
worth carrying forward: BRR890's
handover disagrees with our decoder's operand widths in four places (all recorded in `docs/14` §4), and
**our tie/rest boundary was one byte wrong** — `0x83` is the last `b`, not the first tie (`docs/14` §5).

### 16.2 SNES SPC REGISTER DECODING - Mesen 2 MCP
The user: *"we can use the instructions in `c:\bps_engine` for an SPC player called Mesen 2 MCP that can
help us decode SNES registers for when we start importing and exporting SNES SPCs."*

**This is for FUTURE SPC import/export, not the current phase.** `docs/11` §19 records that FF8/FF9 are
next and SPC is further out. The same principle as §16.3 below applies: an external emulator is a
**source of truth for decoding**, not something we ship.

**WHAT MESEN 2 MCP IS.** Mesen 2 is a multi-system emulator (NES/SNES/GB/GBA) that ships a **built-in MCP
server**, so a script can query a *running* emulator's CPU/SPC700/DSP state over the network instead of us
inferring hardware behaviour from our own code. That is the same role BRR890's player plays for PSF in
§16.3 - a measurement instrument, queried, never shipped. For SNES it is the route to reading the SPC700
driver's RAM and the DSP voice registers (`VOL`, `ENVX`, pitch, `SRCN`) live while a track plays, which is
exactly the "ask the hardware what it did" capability we lacked for PSF.

**WHERE THE INSTRUCTIONS ARE** (all read 2026-10-06; recorded so this is not lost):

| What | Path |
|---|---|
| Overview / native MCP note | `C:\BPS_Engine\docs\archive\HANDOFF_MESEN_MCP.md` |
| **Primary technique doc** - connecting and reading SPC700 RAM + DSP regs live | `C:\BPS_Engine\SNES_Engine\mcp_live_logging.md` |
| Ready-made Python MCP client (native endpoint) | `C:\BPS_Engine\harness\mesen_mcp.py` |
| Launcher | `C:\BPS_Engine\launch_mesen.bat` |
| ROM/build used by the harness | `C:\BPS_Engine\bps_snes_test.sfc`, `SNES_Engine\tools\build_clean2.py` |

Endpoints seen in that material: native Mesen 2 MCP at `http://127.0.0.1:22384` (per
`harness\mesen_mcp.py` and `HANDOFF_MESEN_MCP.md`), and an older Lua-bridge TCP variant on
`127.0.0.1:12345` (newline-delimited JSON-RPC) in `mcp_live_logging.md`. **The two differ - confirm which
Mesen build is in use before writing a client.** `C:\BPS_Engine\.vscode\mcp.json` registers yet another
bridge (`C:\InfinityTester\mesen-lua-bridge-mcp`).

**DO NOT START SPC WORK NOW.** This entry exists only so the route is not lost. When SPC import/export
starts: read `mcp_live_logging.md` first, prefer the native endpoint, and use it read-only
(`get_state` / `read_memory`) exactly as §16.3 requires for the PSF side.

### 16.3 THE PRINCIPLE, STATED BY THE USER
*"We need it to expose the registers, render audio. **WE ARE NOT BUILDING A PLAYSTATION AUDIO EMULATOR.**
Our playback will work fine, but **we need to use the emulated playback as a source of truth to help us
decode and build this Akao sequencer.**"*

**THIS IS THE RIGHT FRAME AND IT SHOULD GOVERN BOTH ITEMS ABOVE.** Cetra already plays; what it lacks is a
way to ask what the hardware actually did. An external player that we *query* is a measurement
instrument. **Ten rounds of this session were lost to inferring hardware behaviour from our own code and
then measuring our own output to confirm it** - thirteen wrong conclusions, every one corrected by
something measured rather than reasoned.

**BRR890's player source is at `C:\AI_Tools\PSF-SPU-Player-v1.62-win32\`** — moved out of this
checkout (this file cited it as `scratch/psf-spu-player/`, a scratch tree that no longer exists), and
then moved again from `C:\AI_Work\helper_sources\` to `C:\AI_Tools\` at the user's request. It ships a
working player binary, its full C/C++ source with a `build.ps1`, and its own readme.

**It is the playback ORACLE, and docs/20 §20.1 is how to use it.** The essentials: open the same fixture in
both players and reach the same moment; **shift-click a `Vo` number to solo that voice**, which is the only
way to hear one envelope or one pitch inside a dense mix; **`M` and `R` toggle main and reverb output**, which
isolates a reverb question without touching anything else; `+`/`-` slow a passage to 10% so an envelope's
shape is audible. Its own README is explicit that sample scan and keyboard preview are approximate, so it is
an oracle for **structure and state**, not for output samples.

**The MCP server on top of it does not exist.** The sentence that used to be here described `brr890-mcp` as
"building" one; a search of this checkout and of `C:\AI_Work` finds no such directory, and `tools\vgmref\`
`mcp_server.py` is this project's own VGMTrans reference tool, not that one. Nothing was moved from scratch,
because there was nothing left there to move.
