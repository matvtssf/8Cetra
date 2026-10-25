# 11. Open work — requested, in progress, and known incomplete

Nothing here is a claim that something works. This file exists so that a request made in conversation
cannot be lost between rounds, and so that a half-finished diagnosis is written down as half-finished.

**The `app/main.cpp` and `build\app` references below are historical.** They record rounds worked in
the Win32 shell, which Q7 retired (docs/archive/17-qt-migration-plan.md); the application is now the Qt shell
(`ui/`, `build-ui/ui/akseq-qt.exe`). Leaving them as written is deliberate — they are the evidence for
what was tried and what it cost.

## 0. CURRENT OPEN WORK (2026-10-25)

**Feature rounds are closed (owner, 2026-10-25) — bug squashing only.** Current open work:

1. **Fixtures:** `FF123NES/` (the three NES ROMs) is absent, so `nes_volume`, `nes_notes` and
   `selftest-nes-import` SKIP; the user must re-supply the ROMs. A skip is not a pass.
2. **Workspace-cleanup follow-ups:** `docs/audits/09-workspace-cleanup-audit-2026-10-25.md` §14 lists the
   uncertainties; `.mimocode/node_modules` and the band-D INVESTIGATE scratch items are owner decisions.
3. **07-fix-status "Still open" remainder** (2026-10-17 round): S-09 per-archive digest, G-05 glob rescope,
   H-06. H-04 is closed — the locked WAV is gone (audit 09 §12).
4. **Archive/handover docs** are annotated historical where their rounds completed — do not restart them.

Everything from §11.1 down is a dated running record (last round 2026-10-11/12), not current status.

---

## Contents

- [11.1 Requested: modulation indicators on the track list, with a modal](#111-requested-modulation-indicators-on-the-track-list-with-a-modal)
- [11.2 Requested: repeated regions shown as blocks with a repeat count](#112-requested-repeated-regions-shown-as-blocks-with-a-repeat-count)
- [11.3 A song that rendered 200 times slower than the others — **FIXED**](#113-a-song-that-rendered-200-times-slower-than-the-others-fixed)
- [11.4 Corrections made this round, recorded so they are not re-derived](#114-corrections-made-this-round-recorded-so-they-are-not-re-derived)
- [11.5 The editor's core promise — VERIFIED, and it was never broken](#115-the-editors-core-promise-verified-and-it-was-never-broken)
- [11.6 Locale audit: no missing keys, and one dead string](#116-locale-audit-no-missing-keys-and-one-dead-string)
- [11.7 The settings diagnostics were recorded, tested, and never shown — FIXED](#117-the-settings-diagnostics-were-recorded-tested-and-never-shown-fixed)
- [11.8 Settings persistence — verified end to end, and it had never been exercised](#118-settings-persistence-verified-end-to-end-and-it-had-never-been-exercised)
- [11.9 The BPM field worked, and appended instead of replacing — FIXED](#119-the-bpm-field-worked-and-appended-instead-of-replacing-fixed)
- [11.10 Seeking works; the help was ambiguous about WHICH ruler](#1110-seeking-works-the-help-was-ambiguous-about-which-ruler)
- [11.11 The note drag works; Export PSF looks disabled while an edit is pending](#1111-the-note-drag-works-export-psf-looks-disabled-while-an-edit-is-pending)
- [11.12 The reverb level is now a setting, because the right value is a guess](#1112-the-reverb-level-is-now-a-setting-because-the-right-value-is-a-guess)
- [11.14 Opcode census: noise is used by NOTHING, so the noise gap is closed](#1114-opcode-census-noise-is-used-by-nothing-so-the-noise-gap-is-closed)
- [11.15 The depth fades are implemented, and the count that nearly sent me the wrong way](#1115-the-depth-fades-are-implemented-and-the-count-that-nearly-sent-me-the-wrong-way)
- [11.16 A real gap list, after two wrong ones](#1116-a-real-gap-list-after-two-wrong-ones)
- [11.17 `0xA4` PitchSlide: implemented](#1117-0xa4-pitchslide-implemented)
- [11.18 The gap list ranked by IMPACT, which is not the same as by count](#1118-the-gap-list-ranked-by-impact-which-is-not-the-same-as-by-count)
- [11.19 A third method for "unhandled", and the third one to over-count](#1119-a-third-method-for-unhandled-and-the-third-one-to-over-count)
- [11.20 The reference, read properly — and the overlay family is a no-op](#1120-the-reference-read-properly-and-the-overlay-family-is-a-no-op)
- [11.21 PanLfo implemented, and the reference has now corrected two inferences and confirmed three](#1121-panlfo-implemented-and-the-reference-has-now-corrected-two-inferences-and-confirmed-three)
- [11.22 Vibrato and tremolo shared ONE wave — not just a rate](#1122-vibrato-and-tremolo-shared-one-wave-not-just-a-rate)
- [11.23 `0xD8` Tuning implemented — and §11.18.3 was wrong about it by a factor of sixty](#1123-0xd8-tuning-implemented-and-11183-was-wrong-about-it-by-a-factor-of-sixty)
- [11.24 Does it reach the real songs? A sweep with a control](#1124-does-it-reach-the-real-songs-a-sweep-with-a-control)
- [11.25 The sweep is now a tool, with the control built in](#1125-the-sweep-is-now-a-tool-with-the-control-built-in)
- [11.26 The instrument database, first half: the names reach the app](#1126-the-instrument-database-first-half-the-names-reach-the-app)
- [11.27 The tab click was never broken — my harness posted the wrong message](#1127-the-tab-click-was-never-broken-my-harness-posted-the-wrong-message)
- [11.28 A live harness, and the tab click still does not fire](#1128-a-live-harness-and-the-tab-click-still-does-not-fire)
- [11.29 The tab click works. My harness was adding a frame offset to CLIENT coordinates.](#1129-the-tab-click-works-my-harness-was-adding-a-frame-offset-to-client-coordinates)
- [11.30 The GUI smoke test is in the gate, and it was the app that was right](#1130-the-gui-smoke-test-is-in-the-gate-and-it-was-the-app-that-was-right)
- [11.31 The soundfont scan: 18 names added, and the positional hypothesis rejected](#1131-the-soundfont-scan-18-names-added-and-the-positional-hypothesis-rejected)
- [11.32 The Origin field: it accepted a click and ignored every keystroke](#1132-the-origin-field-it-accepted-a-click-and-ignored-every-keystroke)
- [11.33 The Songs tab has a detail panel, and a flaky test does not belong in the gate](#1133-the-songs-tab-has-a-detail-panel-and-a-flaky-test-does-not-belong-in-the-gate)
- [11.34 Counted per-channel loops are ignored by playback — 62 of 90 songs](#1134-counted-per-channel-loops-are-ignored-by-playback-62-of-90-songs)
- [11.35 The naming pass, reconciled — and a commit-hygiene correction](#1135-the-naming-pass-reconciled-and-a-commit-hygiene-correction)
- [11.36 Counted loops: the Player expands them now — 35 of 90 songs change, and 27 do not](#1136-counted-loops-the-player-expands-them-now-35-of-90-songs-change-and-27-do-not)
- [11.37 The loop test found a real bug — and then I chased three wrong causes before measuring](#1137-the-loop-test-found-a-real-bug-and-then-i-chased-three-wrong-causes-before-measuring)
- [11.38 The `count 5` anomaly was my own broken experiment, and the expansion was right all along](#1138-the-count-5-anomaly-was-my-own-broken-experiment-and-the-expansion-was-right-all-along)
- [11.39 The loops ARE expanded for real songs — and for `112` that changes nothing audible](#1139-the-loops-are-expanded-for-real-songs-and-for-112-that-changes-nothing-audible)
- [11.40 The 35-of-90 figure is explained, and the loop work is done](#1140-the-35-of-90-figure-is-explained-and-the-loop-work-is-done)
- [11.41 Loop regions on screen: one block per region, with its repeat count](#1141-loop-regions-on-screen-one-block-per-region-with-its-repeat-count)
- [11.42 The loop region count is editable in the model — and the control is deliberately not wired yet](#1142-the-loop-region-count-is-editable-in-the-model-and-the-control-is-deliberately-not-wired-yet)
- [11.43 The region click was wired, verified twice, and both verifications were invalid — so it was reverted](#1143-the-region-click-was-wired-verified-twice-and-both-verifications-were-invalid-so-it-was-reverted)
- [11.44 `tools/gui_shot.ps1` — a capture that refuses to lie, and it corrects the last round](#1144-toolsguishotps1-a-capture-that-refuses-to-lie-and-it-corrects-the-last-round)
- [11.45 With a trustworthy instrument the click still does not work — and that is now a measurement](#1145-with-a-trustworthy-instrument-the-click-still-does-not-work-and-that-is-now-a-measurement)
- [11.46 The capture tool found two more faults in itself, and refused to let me conclude anything](#1146-the-capture-tool-found-two-more-faults-in-itself-and-refused-to-let-me-conclude-anything)
- [11.47 Region blocks are outlines, only the badge is the control, and the SEQUENCER list is gone](#1147-region-blocks-are-outlines-only-the-badge-is-the-control-and-the-sequencer-list-is-gone)
- [11.48 Slur and legato work — 0xCC/0xCD now bend the sounding voice instead of retriggering it](#1148-slur-and-legato-work-0xcc0xcd-now-bend-the-sounding-voice-instead-of-retriggering-it)
- [11.49 The slur is visible: a curve between the two notes a 0xCC connects](#1149-the-slur-is-visible-a-curve-between-the-two-notes-a-0xcc-connects)
- [11.50 The legato WAS broken on real music, and the test could not see it](#1150-the-legato-was-broken-on-real-music-and-the-test-could-not-see-it)
- [11.51 Stop and pause ring out instead of cutting the reverb](#1151-stop-and-pause-ring-out-instead-of-cutting-the-reverb)
- [11.52 The Folder button and the file list move onto the Song list tab, below the header](#1152-the-folder-button-and-the-file-list-move-onto-the-song-list-tab-below-the-header)
- [11.53 Double-clicking the application opened it with no songs](#1153-double-clicking-the-application-opened-it-with-no-songs)
- [11.54 THE SLUR HAD NEVER WORKED — the tests were looking at the wrong thing, and the user said so](#1154-the-slur-had-never-worked-the-tests-were-looking-at-the-wrong-thing-and-the-user-said-so)
- [11.55 Vibrato and tremolo DO modulate - measured, because the slur taught me not to assume](#1155-vibrato-and-tremolo-do-modulate-measured-because-the-slur-taught-me-not-to-assume)
- [11.56 Stop never stopped - because round 155's edits had not landed and I reported them as done](#1156-stop-never-stopped-because-round-155s-edits-had-not-landed-and-i-reported-them-as-done)
- [11.57 The "articulations show as unnamed" report, re-checked in its own scenario](#1157-the-articulations-show-as-unnamed-report-re-checked-in-its-own-scenario)
- [11.58 "The instruments say they are not named" - and it was the harness's fixture copy](#1158-the-instruments-say-they-are-not-named-and-it-was-the-harnesss-fixture-copy)
- [11.59 The stop check now works, and it would have caught the bug that reached the user](#1159-the-stop-check-now-works-and-it-would-have-caught-the-bug-that-reached-the-user)
- [11.60 The vibrato depth: the rule is applied exactly, and whether 3.9 cents is right is a question for an ear](#1160-the-vibrato-depth-the-rule-is-applied-exactly-and-whether-39-cents-is-right-is-a-question-for-an-ear)
- [12.1 The fade question, and a finding that is not yet pinned down](#121-the-fade-question-and-a-finding-that-is-not-yet-pinned-down)
- [12.2 The effects layer the user asked for](#122-the-effects-layer-the-user-asked-for)
- [12.3 Still open from the core phase](#123-still-open-from-the-core-phase)
- [12.4 FOUND: every volume change during a held note was inaudible - so no fade in the game worked](#124-found-every-volume-change-during-a-held-note-was-inaudible-so-no-fade-in-the-game-worked)
- [12.5 The MML tab, the F1 overlay, and a buffer overflow that looked like flakiness](#125-the-mml-tab-the-f1-overlay-and-a-buffer-overflow-that-looked-like-flakiness)
- [12.6 The volume lane, restored and drawn](#126-the-volume-lane-restored-and-drawn)
- [12.7 Stop: the release was right all along, and the window was cutting it](#127-stop-the-release-was-right-all-along-and-the-window-was-cutting-it)
- [12.8 Stop, properly this time: the cue stream was still running](#128-stop-properly-this-time-the-cue-stream-was-still-running)
- [12.9 The reference, read rather than driven - and it names the songs that break](#129-the-reference-read-rather-than-driven-and-it-names-the-songs-that-break)
- [12.10 The 0xF0 census, and the bug read out of both implementations](#1210-the-0xf0-census-and-the-bug-read-out-of-both-implementations)
- [12.11 THE DESYNC, FOUND: 0xF0 skips its own loop's tail on the final pass](#1211-the-desync-found-0xf0-skips-its-own-loops-tail-on-the-final-pass)
- [12.12 THE DESYNC, FIXED: the loop's shift was never carried past the `LoopUntil`](#1212-the-desync-fixed-the-loops-shift-was-never-carried-past-the-loopuntil)
- [12.13 THE LAST DECODER DIVERGENCE: a drum kit ignores the octave register](#1213-the-last-decoder-divergence-a-drum-kit-ignores-the-octave-register)
- [12.14 METRIC FAILURES, twice in the same file: a passing check that could not fail](#1214-metric-failures-twice-in-the-same-file-a-passing-check-that-could-not-fail)
- [13. THE VIEW: a velocity lane, the panbrello band, an effect rack, live channel names](#13-the-view-a-velocity-lane-the-panbrello-band-an-effect-rack-live-channel-names)
- [13.10 The Playstation hardware features are now REACHABLE (NON, PMON, NoiseClock)](#1310-the-playstation-hardware-features-are-now-reachable-non-pmon-noiseclock)
- [13.10 What changed after §13 was written](#1310-what-changed-after-13-was-written)
- [14. The AKAO sample layout, measured from the driver itself](#14-the-akao-sample-layout-measured-from-the-driver-itself)
- [15. The instrument indirection we do not have](#15-the-instrument-indirection-we-do-not-have)
- [16. THE CHOIR, AND THE FF7 LAYOUT - answered from the scanner](#16-the-choir-and-the-ff7-layout-answered-from-the-scanner)
- [17. `102a` IS NOT BROKEN - IT IS A TWENTY-SECOND FADE-IN, and now it is measurable](#17-102a-is-not-broken-it-is-a-twenty-second-fade-in-and-now-it-is-measurable)
- [18. THE NAMES MAY BE MISALIGNED - the most promising lead so far](#18-the-names-may-be-misaligned-the-most-promising-lead-so-far)
- [19. NEW MANDATE - instruments, samples and drum kits (user, this round)](#19-new-mandate-instruments-samples-and-drum-kits-user-this-round)
- [20. THE 2A03 IMPORT ASKS FOR LEGATO NOW - and the layout had been eating the first event of every imported track](#20-the-2a03-import-asks-for-legato-now-and-the-layout-had-been-eating-the-first-event-of-every-imported-track)
- [21. FF2 CHICOBO: THE TRACK NAMES WERE ALREADY RIGHT, AND THE LOOP PROBLEM IS THE PLAYER'S ONE WINDOW](#21-ff2-chicobo-the-track-names-were-already-right-and-the-loop-problem-is-the-players-one-window)
- [22. THE ROWS CHANGED WHEN YOU PRESSED PLAY, AND THE DIVIDER WAS BEING REWRITTEN BY THREE HANDS](#22-the-rows-changed-when-you-pressed-play-and-the-divider-was-being-rewritten-by-three-hands)
- [43. FF123 MAPPING, REVERB AND PSF EXPORT - OPEN ITEMS (2026-10-11, late)](#43-ff123-mapping-reverb-and-psf-export-open-items-2026-10-11-late)
- [44. THE DESYNC COMPARISON - THE ORACLE IS UP, AND THE RECIPE THAT WORKS](#44-the-desync-comparison-the-oracle-is-up-and-the-recipe-that-works)
- [45. THE VERIFICATION BAR, WITH THE INVOCATION EACH CHECK NEEDS](#45-the-verification-bar-with-the-invocation-each-check-needs)

## 11.1 Requested: modulation indicators on the track list, with a modal

**Asked for directly.** On the **track list view** (not the piano roll), each track needs indicators
showing where a vibrato or tremolo has been **turned on** and where it has been **turned off**. Clicking
one opens a **modal** showing:

- a **visual image of the modulator shape** in use, and
- the modulator's **stats, editable** (delay, rate, depth, shape).

What already exists to build on: `Sequence::reverbType`-style state is decoded per event, the
modulation opcodes are `0xB4`/`0xB5`/`0xB6`, `0xB8`/`0xB9`/`0xBA` and `0xBC`/`0xBD`/`0xBE`, and as of
round 68 the actual **shapes are carried in code** (`core/include/akseq/play/lfo_forms.h`, generated
from the driver's own tables). So the modal's picture can be drawn from `LfoForm::value()` directly
rather than from an illustration.

### Progress

| part | state |
|---|---|
| spans: where modulation is on, per track | **done** — `edit::modulationSpans`, validated against all 90 songs by `psfinfo --modulation` |
| badges on the arrangement rows | **done and seen on screen** — green for vibrato, grey notches for off |
| badge click | **done** — opens the modal |
| editable settings | **done** — `edit::setModulation` rewrites the operands in place |
| **the modal window** | **done and seen on screen** |

The modal is drawn as an **overlay in the main window**, not as a second `HWND`. It has to block the
arrangement pane's own clicks to be modal at all, and consuming them in the existing mouse handler is
both less code and harder to get wrong than a nested message loop. While it is open it owns the mouse
and the keyboard; Escape or the Close button dismisses it.

**The curve is the driver's own waveform, not an illustration of one.** `LfoForm::value()` reads the
table the FF7 driver ships, so what is plotted is what will be played — and the difference is visible.
Pressing `shape` + on a span using shape 6 redraws it as shape 7, and the picture goes from a sine that
**grows from small to full amplitude** to a **constant full sine**. That is exactly what the two forms
are, and it is visible rather than asserted.

Each setting has a decrement and an increment. A change goes through `setModulation` and then
`applyModelChange`, so it joins the undo stack and the badges follow it like every other edit. It is not
a length-changing edit: the operands are inline, so no byte moves and no shift is needed.

**Deliberately done in this order.** The editable half came before the window because writing a setting
back is the part that can be wrong in a way no window would reveal. `setModulation` returns false and
changes **nothing** when the span's event indices are missing or point at the wrong opcode, because
writing operands over whatever event happened to sit at an index would corrupt a stream that still
encodes and still plays — the worst kind of wrong.

Still open on this request: nothing. The badges, the click, the modal, the picture and the editing are
all in and seen working.

## 11.2 Requested: repeated regions shown as blocks with a repeat count

**Asked for directly.** The suggestion for the UI is separated region blocks with a small **repeat
indicator number** in the corner showing how many times the block repeats.

### The playback half is FIXED — the report was a truncation, not a missing repeat

The complaint was *"a lot of songs aren't playing correctly right now because certain notes are supposed
to repeat play, but currently they don't and it goes to the next session, so some music doesn't play
correctly because the sequence goes out of sync."*

**It was not a repeat that was missing. It was music being thrown away.** The player closed a song loop
at the tick of the `0xC9 LoopUntil`, and every looping track in the FF7 set carries music *past* that
point. `psfinfo --loops` now reports this directly:

```
before the fix
101 The Prelude      loop 3072 ..  6144 of 10049 ticks  (31%)  [13/13 loop, 13 past the loop end]
102a Opening         loop 2160 .. 20238 of 22081 ticks  (82%)  [16/16 loop,  7 past the loop end]
111 Fanfare          loop  432 ..  1008 of  2401 ticks  (24%)  [16/16 loop, 16 past the loop end]

songs                             : 90
with a counted loop               : 62
  spanning to the end             :  2
  DISCARDS music past the loop end: 60
```

**60 of the 62 songs with a counted loop were discarding music** — 39% of The Prelude, never played
more than once and then skipped on every repeat. That is what "goes out of sync" sounds like.

The decoder's own comment settled which reading was right: *"the code after the LoopUntil **IS the rest
of the music**"*. A file does not carry 39% unreachable content on purpose. The loop is now taken from
the repeat point **to the end of the sequence**, which is also the standard PSF model:

```
after the fix
101 The Prelude      loop 3072 .. 10049 of 10049 ticks  (69%)  [13/13 loop, 0 past the loop end]
102b Bombing Mission loop   32 .. 16129 of 16129 ticks (100%)  [16/16 loop, 0 past the loop end]

  spanning to the end             : 62
  DISCARDS music past the loop end:  0   (must be 0)
```

`tests/playback_window.cpp` now carries the invariant as a check, and `psfinfo --loops` prints the same
number with `(must be 0)` beside it so a regression is visible rather than inferred.

### CORRECTED: the `0xC9` count is NOT "always absent" — that table was measured from the wrong field

The table that stood here read:

```
0xC9 LoopUntil events: 387
  operand 0x0: 387        every single one
```

**It is wrong, and it is wrong in the most expensive way: a mis-measurement that agreed with itself 387
times.** The census printed `target`, which is always `0` for a `0xC9` — a LoopUntil carries a COUNT, not
a jump address — and the zero was read as "no count given". It was then propagated into the expansion's
design and into the loop model below, three rounds of reasoning standing on a column of zeros.

MEASURED CORRECTLY (2026-10-06, `tests/diag_song.cpp`, all 90 files):

```
0xC9 LoopUntil events: 1225
  with a real, non-zero count: 1225      every single one
  counts run 2 .. 208
  102a Opening ~ Bombing Mission alone: 86 events, all 86 with a real count
  songs with at least one counted loop: 62
```

So a `0xC9` operand is a real repeat count, `0` means 256 as the format says, and **no FF7 song carries
"no count given"**. The MML "a bracket with no number means loop forever" reading has no evidence behind
it in this set. `tools/psfinfo/main.cpp:471` already carried a comment admitting the field confusion;
the numbers above are the corrected measurement.

**What the wrong number cost.** The count is what tells the player how many times a body repeats, so this
is load-bearing. See 12.12: the expansion repeated each body `count` times but never carried the shift
past the loop, which folded the timeline in 62 of the 90 songs.

### The loop model, corrected

The old text here argued that the tail after a `LoopUntil` is "normally unreachable in the driver" and
that playing the whole sequence once and then looping from the `LoopStart` was a deliberate divergence.
With real counts that reading is gone: the driver repeats the body `count` times and **then continues at
the code after the `LoopUntil`**, which is why that code exists at all.

| | first pass | then |
|---|---|---|
| driver (VGMTrans `EVENT_LOOP_UNTIL`) | repeats the body `count` times | continues after the `LoopUntil` |
| **this project** | the same | the same, then loops from the song's loop point at the end |

**Inline repeats ARE unrolled**, and always were — the expansion in `Player` repeats the body `count`
times before the cues are built. What it did not do was advance the timeline past the loop, so the events
after a `LoopUntil` were scheduled EARLIER than events the loop had already emitted. That is fixed;
docs/11 12.12 has the measurement and the rule.

**The repeat-count UI is therefore buildable**: there are 1225 counts to show, 2..208. The note below
said not to build it because "there is no count to show" — that was the mis-measurement talking.

## 11.3 A song that rendered 200 times slower than the others — **FIXED**

**Fixed in the pitch counter.** `Pitch::counter` was `std::uint32_t` and only ever grows — the whole
part is read as a position and never consumed, because the voice tracks its block position separately.
Once it wrapped, `advance` computed `(counter >> 12) - before` on the wrapped value and **underflowed to
about 2^20**. The caller loops once per returned sample, so **one output sample decoded a million ADPCM
blocks**.

It is 64-bit now, and the three checks that would have caught it are in `test_spu_pitch.cpp` (195
checks, up from 192). **Restoring the 32-bit counter makes the new test fail with `advance() returned
4293918724 whole samples`** — verified, so the test can actually fail.

**The result**: `102a Opening ~ Bombing Mission` went from **10.97 s to 0.06 s** for 20 seconds of
audio, and the per-second column is flat:

```
  audio-pos   ticks     cues   notes      ms
   14.000s    1118.0     540     14      2.7
   15.000s    1197.9     571     16      2.8     <-- was 11051.4
   16.000s    1277.7     605     20      2.9
```

**IT WAS NOT ONLY A SPEED BUG.** At the wrap the voice's sample position jumped wildly, which is
audible: a loud glitch or a note cutting off. **A note only wraps the counter if it is HELD long
enough**, and that length falls with pitch: 102a hit it at 15 seconds on a note at `key 87`, roughly
19 semitones above its unity key, which wraps in about **8 seconds** rather than 24. So the exposure is
sustained notes and long ties rather than whole songs — see 11.3.3 for the arithmetic. It remains a
strong candidate for the reported *"notes stopping / cutting off during playback"*.

The golden-digest gates did **not** catch it because the reference renders are shorter than the wrap
point. That is worth remembering: a digest test only protects the audio it actually covers.

### 11.3.1 How it was found

`psfinfo --render` prints the wall-clock time for each second of audio, and that column is what turned a
three-round dead end into an answer. Everything before it was wrong:

| hypothesis | how it died |
|---|---|
| the reverb | stubbing `SpuReverb::process()` changed 76.89 s to 78.52 s — not at all. The comparison that implicated it was **confounded**: 102a has 16 tracks and the song it was compared against has fewer. |
| the counted loop | `loop wraps: 0`, and the loop end is at tick 22080 of a 342-second window |
| the filename | a copy named `plain.minipsf` is equally slow |
| event count | 6805 against 102b's 5042, and 102b is fast |
| the tempo map | one event; the most in the set is 15 |
| the constructor | runs once, and a 14-second render was fast |
| ExpressionFade | clamped to at most 64 steps, and the cue count over the slice rises by 31 |

The timing column showed the cost was in **one second**, and the counters showed it was **two notes**
(the note count rises by 2 while the cue count rises by 31). From there the only per-sample loop with an
unbounded trip count was `while (moved > 0)` in `Voice::advancePitch`, and `moved` came from a counter
that could wrap.

**The timing column stays.** It costs one `std::chrono` call per second of audio.

### 11.3.2 The invariant was in a comment, and there is only one like it

The runaway was possible because `advancePitch` **trusted a delta it never checked**. The comment said
the counter "may move forward by at most 0x3FFF", and the whole loop is bounded by that being true. It
was not true, and nothing enforced it.

**Every comment in the core that asserts an arithmetic invariant was then audited**, looking for the
same trap. There is exactly one: that one. The others are prose about a model (`song_edit.h` — a note
byte can name only a pitch class), a documented API contract (`machine.h` — execute at most N
instructions), a provenance note (`piano_roll.h`), a parser rule (`psf_file.cpp`) or test commentary.
`undo.h` says its cost "is bounded by capacity", which is a real bound and is enforced.

So the assumption was both load-bearing and unique, and it is now fixed at the root: the counter is 64
bits, and `test_spu_pitch.cpp` asserts `advance` never returns more than a legal four whole samples,
which is the property the loop actually needs.

**A defensive bound was also added**, because this class of bug is expensive to diagnose — it cost
three wrong hypotheses and two rounds. `advancePitch` clamps the delta at four. The clamp is
**unreachable** while the counter is 64 bits and the test holds, and it is written to say so; its value
is that any future surprise becomes a bounded glitch instead of an 11-second freeze.
### 11.3.3 The audit: it was the only one, and how far it reached

**Every other accumulator in the chip was checked.** The only one that grows without bound was the pitch
counter. `Ramp` in `spu_adsr.h` also holds a `std::uint32_t counter`, and it is **correct**: `tick`
early-returns when `cycles == 0`, so the counter is never even incremented on a frozen segment, and it
resets `counter = 0` as soon as the interval elapses. That is the pattern done right, and the pitch
counter lacked both halves of it.

**How far the bug reached.** `pitchCounter.reset()` *is* called on every key-on, so the counter restarts
per note. The length that matters is **how long the VOICE is held**, and in AKAO that is not the note's
duration: a **tie** produces no NoteOn at all. It pushes the track's pending note-off later
(`player.cpp:550`), so a tied chain keeps one voice sounding, **without re-keying**, for the sum of all
its segments. That is the real exposure:

| | step | samples to wrap |
|---|---|---|
| at unity pitch | 0x1000 | 2^20 = **23.8 s** |
| `key 87`, ~19 semitones above a unity key of 68 | ~0x3000 | ~2^19 = **~8 s** |

So **a tied passage held past 8-24 seconds wraps the counter**, and each voice does it **once**, at the
moment it crosses 2^32. The output is a click or a truncated note rather than a wrong pitch, which is why
it reads as *"notes stopping / cutting off"* rather than detuning.

**This makes the tie machinery the direct link to the user's report**, and 102a is the proof: its slow
slice sat at tick 1152, where the disassembly shows `op 84 Tie` with `dur 190` — and 190 ticks is only
about 2.4 seconds, far too short to wrap on its own. It wrapped because ties **extend** it. The model's
`0x86` tie byte occurs 5,128 times across the set.

**AND IT IS AUDIBLE, measured rather than argued.** The same song was rendered with the counter
temporarily narrowed back to 32 bits and with the fix, and the two files compared sample by sample:

```
frames: 882000
samples differing: 469287 of 1764000      (27% of the file)
first difference at 14.678 s
worst difference at 14.805 s:  old 8174   new -1036     -> a 9210-unit jump
```

9210 units is **28% of full scale**, at **14.678 seconds** — the same second the timing spike named.
Everything after that point differs too, 27% of the file, because the voice had jumped to the wrong
place in the sample and stayed there. So the audible result is a **loud click followed by a
wrong-sounding note**, which is what *"notes stopping / cutting off during playback"* sounds like.
**HOW FAR IT REACHED, measured over all 90 songs.** Every song was rendered for 40 seconds with the
counter temporarily narrowed back to 32 bits, then again with the fix, and the results compared two
ways.

**By time** — the same 90 renders, same build options, same output paths:

```
  with the 32-bit counter : 669.6 s   (7.4 s per song)
  with the 64-bit counter :  13.4 s   (0.15 s per song)
```

**656 seconds of stalls.** At roughly 11 seconds per occurrence that is **about 60 of the 90 songs**
freezing for ~11 seconds each during their first 40 seconds. This is not disk: creating the files was
timed separately and is 0.13 s whether the file is new or being overwritten.

**By audio** — comparing MD5 of every rendered pair:

```
  DIFFER:     2 songs    102a Opening ~ Bombing Mission, 302 Life Stream
  IDENTICAL: 88 songs
```

**So the two measures say different things, and both are true.** For most affected songs the runaway
advance landed back on the same block, so the audio came out right and only the **stall** was audible.
For two songs it landed somewhere else and the **audio was corrupted** as well — 27% of the file in
102a, with a 28%-of-full-scale jump at 14.678 s.

**THE FIX CLOSES IT ACROSS THE WHOLE SET.** The same sweep, run again with the 64-bit counter:

```
  all 90 songs, 40 s of audio each: total 13.9 s, average 0.155 s, worst 0.22 s
  no song took over 1 second
```

Against **669.6 s** before. The worst song in the collection now renders its first 40 seconds in
**0.22 s** — about **258x real time** — so nothing can stall playback any more. This is the check that
found the bug, run again to confirm it is gone, and it is the one to re-run if a performance problem is
ever reported again.
**An 11-second freeze, and in two songs a loud click followed by a wrong-sounding note, is exactly what
"notes stopping / cutting off during playback" describes.** That is the strongest evidence this project
has that the reported fault is fixed.
**The golden digests did not catch it** because the reference renders are shorter than the wrap point.
A digest test only protects the audio it actually covers.

**One process note.** The regression test reported a failure immediately after the fix, and it was a
**stale binary**: the counter had been temporarily narrowed back to 32 bits to prove the test could
fail, and the header was restored *without rebuilding*. `ctest` does not build. `tools/verify_both.ps1`
does, which is why the runs that go through it were valid and the bare `ctest` was not. Rebuild after
restoring an experiment, always.
## 11.4 Corrections made this round, recorded so they are not re-derived

- **The reverb diagnosis in `docs/08` §8.12.1 was wrong** and has been replaced. The comb taps are
  read-only by design and *are* loaded from the preset; the silence came from the **buffer wrap** and
  the **two-half L/R layout**, which psx-spx states explicitly. §8.12.1 now carries the correct model.
- **`0xB4`'s third operand is the modulator SHAPE, not the depth.** The depth is `0xB5`. This was
  established by the operand census (`0xB4` 1077 events against `0xB5` 1075, paired) and confirmed
  independently by vgmtrans' decoder and by the driver decompilation.
- **The vibrato depth rule is documented, not guessed**: bit 7 of the depth byte selects the range
  (±50 cents or ±700 cents) and the low seven bits scale within it. This project previously read it as
  sixteenths of a semitone, which made it about **sixteen times too deep**.
- **`0xDD`/`0xDE` are RESOLVED as depth fades, on evidence this project had already recorded
  elsewhere.** akao2mml's FF7 section calls them **LFO effective time**; vgmtrans calls them **depth
  fade**. That was written down as contested and left there. But
  [08-playback-fidelity.md](08-playback-fidelity.md) §8 records their operands as **`(36, 0)` in all 14
  events** — a **from → to range**, which is what a fade is and is not what a duration is. A duration
  would be one value; an LFO's "effective time" would not be a pair ending at zero.
  **So they are `VibratoDepthFade` and `TremoloDepthFade`, exactly as the decoder has always named
  them**, and the 14/14 pairing recorded in §11.14 is the same fact from another angle: a fade has to be
  started and then stopped. **The only thing unresolved was which document was believed.**

### 11.4.2 The same mistake three times: the measurement was right, the comparison was wrong

Three times in this project I have drawn a confident and **wrong** conclusion from a correct
measurement, by comparing the wrong things:

1. **"The reverb caused the slow render."** I compared two *different songs* and called it a comparison
   of two code paths. 102a has 16 tracks; the song I used against it has fewer.
2. **"All 90 songs have distinct banks"** — twice. First by grouping on `string.GetHashCode`, which is
   not a content hash. Then by comparing the *whole* dump, whose first line is the song's own filename,
   so every dump differs trivially.
3. **"Seven advertised shortcuts do not exist"**, reported as CONFIRMED with a table. I grepped for
   `VK_Z`, `VK_0`, `VK_M` and found none. The handlers use **character literals** — `case 'Z':`,
   `case '0':`, `case 'M':`. All seven exist, and `case 'S':` handles *both* `Ctrl+S export` and bare
   `S solo`.

**The measurement was cheap and correct every time. The error was always in the JOIN between the
measurement and the claim.** So the rule worth keeping:

> Before writing "CONFIRMED", ask what **else** the evidence is consistent with.

In case 3, "there is no `VK_Z` in the file" is equally consistent with "the code spells it `'Z'`", and
one more grep would have shown it. In case 1, "the two renders differ by 65 seconds" was equally
consistent with "these are different songs".

**What this round did establish**, since the audit was worth running anyway:

- the tool's usage block is now correct for **every** flag (four were fixed; the other fifteen, plus
  `--spu` and `--run`, were verified against their arguments);
- `locales/en.txt` and `locales/ja.txt` hold the **same 104 keys**, so nothing falls back silently;
- the **F1 help overlay is accurate** — every key it lists is handled, including the ones I wrongly
  reported missing;
- the one real gap found was the opposite direction: **`Ctrl+Y` redo worked but was undocumented**, and
  it is now in both locales. The arrow keys, Home and PgUp/PgDn are handled and deliberately not listed;
  they are navigation rather than editing.

### 11.4.3 A check that cannot fail proves nothing — twice in one round

Two near-misses in the same round, both the same shape.

**The help overlay was verified by looking at it.** Pressing F1 and capturing the window shows the
overlay rendering correctly, with every line present and no overflow, including the `Ctrl+Y redo` entry
added this round. That is a real check.

**Then a second check that was not.** A follow-up tried to confirm that Escape closes the overlay by
comparing a pixel signature of the window before and after. The C# helper would not compile — `Add-Type`
needs the assembly passed as `-ReferencedAssemblies`, not just loaded — so every signature came back as
an **empty string**, and the comparisons printed "matches" and "UNCHANGED" because empty equals empty.

**A check whose failure mode is indistinguishable from success is worse than no check**, and this is the
same lesson as the `SpuReverb::process` stub two rounds ago, where "the render is still slow" was
meaningful only because the stub was proved to be active by its unreachable-code warnings. Here there
was no such proof, and the output looked like a pass.

**The rule**: before trusting a check, make it produce a value you can see, and confirm that a
deliberately broken input changes it. The Escape behaviour is not in doubt — it is four lines of
`if (g_app.showHelp) { g_app.showHelp = false; ... }` — but the point is that the check as written
could not have told anyone either way.

### 11.4.4 Testing "notes cutting off" directly — and the trap in the obvious test

The user's item (2) is broad, and everything done for it so far attacks specific causes: the tie-chain
truncation, and the pitch-counter wrap that stalled every tied passage. It is fair to ask what **else**
"notes cutting off" could be, so the obvious direct test is: **does the player trigger as many notes as
the sequence contains?**

The obvious way to run it is wrong, and it produced a table that looked damning:

```
  101 The Prelude                    model   138   rendered   189   ok
  102a Opening ~ Bombing Mission     model   146   rendered     9   DIFFERENCE 137
  110 Fighting                       model   224   rendered   451   ok
  120 Still More Fighting            model   236   rendered   218   DIFFERENCE 18
  302 Life Stream                    model    48   rendered    12   DIFFERENCE  36
  417 World Crisis                   model   302   rendered    34   DIFFERENCE 268
```

**It is apples to oranges.** `model` counts notes in the **whole sequence**; `rendered` counts notes
triggered in a **12-second window**. That is why 417 "drops" 268 of 302 — it is simply a long song
sampled briefly. The two rows that read `ok` are not okay either: they exceed the model because the
counted loop **repeats** the notes, so the relationship is `rendered ≈ model x passes`, and a shortfall
is only meaningful if the window covers at least one full pass.

**This is the fourth instance of the same failure** (see 11.4.2): a correct measurement, joined to a
claim it does not support. The numbers were right; the comparison was not.

**Three attempts, three artifacts.** The second attempt fixed the window: whole declared window,
looping off — and got `MORE by N` on every song, consistently about twenty times over. That
consistency is the tell. The model count came from `--disasm`, which **caps its output at 825 lines**
(a fact already recorded in this project), so `model` was standing in for "the first 825 events", not
the sequence. 138 lines-worth of notes against 2767 actually triggered.

The third attempt is the one that has to be done differently rather than repeated. **The counts cannot
be compared through the CLI**, because every source of a model count is either capped, windowed, or
looping, and the render side already repeats. So it went to a **unit test** instead, where the sequence
is built by hand, the window is derived from the player, looping is off by construction, and both counts
come from the same object.

**IT HAS NOW BEEN ANSWERED, AND THE ANSWER IS CLEAR.** `tests/playback_window.cpp` section [14] builds a
30-note fixture with the cases that would break a counter if anything did — a note at tick 0, a note at
the last tick the sequence allows, keys at both ends of the range, short and long holds, a dense run,
and interleaved ties — and renders one full pass:

```
      model 30 notes, triggered 30, wraps 0
      half a window: 29 notes (the full pass had 30)
```

**Every note in the sequence is triggered, exactly once.** The second line is a negative control: the
same sequence through **half** its window yields **fewer** notes, which proves the count tracks the
render rather than being a constant. Without that line the assertion would be worth much less, and the
first version of this test used the one-note fixture, where it was worth almost nothing.

**So item (2) is still answered only by its specific causes** — the tie truncation and the pitch-counter
wrap — and not by a direct count. Stating that plainly is better than the two tables above, both of
which looked like evidence and were not.

**And `--render` DOES have a `noloop` argument**, as its fifth parameter. The first version of this
section claimed it needed adding. I inferred that from the usage line instead of reading the dispatch
twelve lines below it — which is the 11.4.2 mistake again, in its mildest form.

## 11.5 The editor's core promise — VERIFIED, and it was never broken

Testing that an edit changes what you hear. It does, end to end, and the earlier "discrepancy" recorded
here was **my misreading of a tool's report**, not a defect. Left in as a worked example because the
misreading is the instructive part.

**THE TEST.** `101 The Prelude` copied beside its shared `.psflib`, then a note inserted at track 2,
event 29, key 60:

```
insert  : track 2 event 29, +1 byte at 0x196
          predecessor 192 -> 96 ticks, note itself 96 ticks, key 60
```

**THE RESULT, at every level:**

| level | before | after |
|---|---|---|
| the file | 1413 bytes | **1422 bytes**, different MD5 |
| the decoded model | 4535 events, 2767 notes | **4536 events, 2768 notes** |
| a whole-window render | 2767 notes triggered | **2768** |
| the rendered audio | one MD5 | **a different MD5** |

The disassembly shows the mechanism plainly: the predecessor's `dur 190 d 192` becomes `dur 94 d 96`,
and a new `op 01 Note tick 3552 key 60 dur 94` appears between it and the next event. **Exactly one note
added, the predecessor split to make room, nothing else touched.**

**THE MISREADING.** I first ran this with a 30-second render and reported that the file changed while
the audio did not. The inserted note is at **tick 3552**, which at 154.13 seconds per 10046 ticks is
about **54.5 seconds in** — outside a 30-second window. The tool's message said *"predecessor 192 -> 96
ticks"*, and I read **192 as the note's tick** when it is the predecessor's **duration**. Two renders
at 30 s and 60 s settle it: 482/482 notes at 30 s, and **1005/1006 at 60 s**.

That is the fifth time in this project that a correct measurement was joined to a claim it did not
support (see 11.4.2). The specific shape here is new and worth naming: **a number read out of context
from a tool's own output.** The remedy is the same as always — check what the number refers to before
building anything on it, and if a result is surprising, vary the one thing that should matter. A
60-second window was one command away.

**Two refusals along the way were correct behaviour**, and both are good messages: `add` refuses when
the preceding event is not a note, tie or rest (*"there is no time to subdivide"*), which covers a
song's entire setup region; and `del` refuses when removal would need a duration the format cannot
express (*"merging 192 and 96 ticks gives 288... rounding would silently retime the track"*).

**Still to note**: `--edit-note ... key <newkey> <out>` exists and is missing from the usage block.

## 11.6 Locale audit: no missing keys, and one dead string

`locgen` checks that **en and ja agree with each other** about their key set, and refuses to emit when
they disagree. Nothing checked the OTHER direction: whether the keys **used in the code** exist at all.
A missing one would surface to the user as a raw identifier.

**Every `tr("...")` literal in `app/` and `core/` was extracted and compared with the catalog:**

```
  keys used as literals: 64    defined: 104    missing: 0
```

**So no literal lookup can fail.** The dynamic ones are covered too, by having looked at the app: the
F1 overlay holds its keys in a table (`{"help.mouse", "help.keys"}` and four entry rows) and looks them
up by variable, and the F1 screenshot shows real translated text rather than raw keys.

**THE AUDIT'S OWN LIMIT, which is the useful part.** My first pass reported **40 defined-but-unused
keys**, and that was wrong. The keys are reached through **tables and variables**, which no static
search for `tr("literal")` can see — the F1 overlay and the transport controls both work that way. So
"defined but unused" is not a conclusion this method can reach; only "used but not defined" is.

**A real, if small, result**: `error.load.failed` is a **dead duplicate** of `status.load.failed`. Both
say `load failed: {detail}`; only the second is referenced. The load-error path itself is correct —
`app/main.cpp:1627` wraps the diagnostic detail in `tr("status.load.failed", ...)` and colours it for
both languages, so a failed load **is** translated. The raw `chain:`/`flatten:`/`decode:` prefixes are
the diagnostic detail inside it, which is the right thing for them to be.

**NEARLY CLAIMED AS A BUG.** The three assignments at `main.cpp:488, 493, 498` build raw English
strings, and the catalog holds an unused `error.load.failed` — which together look exactly like an
untranslated error path. It is not: the string is wrapped where it is drawn. Reading the three
assignments without following `loadError` to its use was that same mistake again, and this time the
check happened before the claim rather than after.

## 11.7 The settings diagnostics were recorded, tested, and never shown — FIXED

`settings.h` states the intent plainly: *"VALUES ARE VALIDATED, NOT TRUSTED... the whole point of
clamping and diagnostics is that nonsense is visible."* `parseSettings` records every malformed line in
`Settings::diagnostics`, `clampSettings` repairs every out-of-range value, and the test asserts both —
*"exactly one diagnostic"*, *"and it says what was wrong"*.

**None of it reached the user.** `diagnostics` was referenced only inside `settings.h`, `settings.cpp`
and their test. `app/main.cpp` had **zero** references. A hand-edited or truncated settings file got
silent repairs and no way to find out why a window position or zoom had reset.

**Fixed, and it took three attempts because two things were in the way:**

1. The first wiring called `showStatus`, which was correct-looking and produced nothing on screen.
2. `loadSong` **clears `statusMessage`** (`app/main.cpp:568`), and the app loads its first song during
   window setup — **after** the settings are read — so the notice was wiped before anything painted.
3. The fix therefore needed its own field, `AppState::startupNotice`, which `loadSong` does not touch,
   and the status bar now prefers `explicit message -> startup notice -> bank and audio state`.

**Verified by looking at it**, not by reasoning: launched with a deliberately corrupt settings file
(out-of-range integers, `42abc`, a negative track count, a keyless line, a line with no `=` at all) and
captured the status bar:

```
paused  tick 0 / 10046 | 00:00:00 | settings: 1 line(s) could not be read and used
defaults; first: no '=' in: this line has no equals sign  | [ ] note  shift+[ ] song
```

One diagnostic, because the other seven lines were either valid pairs or **unknown keys** — and an
unknown key is deliberately *not* an error, so a newer version's settings file still loads
(`settings.cpp:147` asserts exactly that).

**Also worth noting**: the app only writes settings on a **clean exit**, which is why the file is
usually absent — every test in this project force-kills it. `build/app/akseq-settings.txt` appears only
after a normal close, which is why the smoke test deletes it as a leftover.

**And the locale key added for this regenerated automatically**, through the dependency added in 11.4:
`[1/1] locgen: locales -> loc_catalog_generated.h  105 keys, en and ja complete`. That fix is already
paying for itself.

## 11.8 Settings persistence — verified end to end, and it had never been exercised

Found while fixing 11.7: the app writes its settings **only on a clean exit**, and **every test in this
project force-kills it**. So the file was normally absent and the round trip had never actually run.

**Half one: it is written.** Launched, then posted `WM_CLOSE` instead of killing the process. It closed
immediately with clean stderr and wrote:

```
# Akao Sequencer settings. Written by the app; safe to read and edit by hand.
# Delete this file to return to defaults.
locale=en            tagCodePage=system
songFolder=C:\AI_Work\Akao_Sequencer\FF7PSF      lastSong=0
windowX=104  windowY=104  windowW=1440  windowH=900  windowMaximized=0
dividerPercent=41    notationZoom=45    arrangementZoom=100    loop=1
```

**Half two: it is read back and applied.** The saved position was edited by hand to a distinctive value
and the app relaunched:

```
  edited:        windowX=271  windowY=163
  actual window: 271,163  1440x900
  restored the edited position: YES
```

So the round trip works, and the file's own claim — *"safe to read and edit by hand"* — is true rather
than aspirational. That is now shown rather than assumed.

**Why this is worth recording**: a persistence path that no test and no manual run ever completes is a
path that is only assumed to work. It happened to work. It would not have been surprising if it had
not, and nothing would have said so.

**Also confirmed while doing it**: a command-line folder still wins over the saved `songFolder`, which
is what stops a saved setting from sending an export into the user's real fixtures — the failure this
project hit once already.

## 11.9 The BPM field worked, and appended instead of replacing — FIXED

The F1 overlay says *"click the BPM to type a tempo"*. That path had never been exercised: the meter
had been, the transport buttons had, the tempo field had not.

**It works.** Clicking opens an entry in the transport row with a visible cursor, digits are taken,
Backspace deletes, and Enter commits. Typing 144 and pressing Enter gives `144.00 bpm`.

**But it APPENDED.** The click handler pre-filled the entry with the current tempo:

```
g_app.tempoEntry = current;      // "81.49"
```

so clicking the readout at `81.49` and typing `144` produced **`81.49144`** — which then **committed
silently**, a tempo of 81.49 to two decimal places. The user has to delete the old value first, and
nothing says so. The prompt right next to it reads *"type a tempo in BPM, then Enter"*, which says the
opposite: typing replaces.

**Fixed**: the entry now starts **empty**, so typing replaces rather than extends, and the current value
moved into the prompt where it is information rather than content:

```
status.tempo.prompt = type a tempo in BPM (now {current}), then Enter; Escape cancels
```

**Verified by doing it both ways.** The first run needed **eight Backspaces** to reach `144.00 bpm`; the
second needed **none** and reached the same value. Same outcome, different procedure — which is exactly
what the fix was meant to change.

**How it was found**: by exercising a path nothing completed, which is the same reasoning that turned up
the settings persistence gap in 11.8. Two rounds, two paths nobody had run, one real defect.

## 11.10 Seeking works; the help was ambiguous about WHICH ruler

The F1 overlay says *"click the ruler to seek"*. There are **two** rulers, both showing measures:

| ruler | what it does |
|---|---|
| arrangement pane, `kArrangementRulerHeight` = 22 | carries the zoom buttons; **does not seek** |
| notation pane, `kNotationRulerHeight` = 16 | **the seek ruler** — click or drag moves the playhead |

Clicking the notation ruler at client x=900 moved the playhead from tick 0 to **5316**, with the
transport reading `01:21.54 / 04:28.00`. So it works, and it works well.

**The help was the problem**: with two rulers on screen and only one of them seeking, *"click the
ruler"* is ambiguous, and the arrangement ruler is the more obvious target because it sits directly
under the transport and carries numbers. **Clarified** in both languages:

```
help.mouse.3 = click the notation ruler to seek, the BPM to type a tempo, the meter to change it
help.mouse.3 = 記譜ルーラーでシーク、BPM で数値入力、拍子で変更
```

**DONE — both rulers seek.** The arrangement pane's x-axis is measured in **blocks**, not the notation
pane's `ticksToPixels`, so it needed its own inverse:

```
tickAtArrangementX(x):
  blockLeft = arr.left + songLayout.labelWidth + 6
  avail     = arr.right - blockLeft - 10        (min 40)
  scale     = avail * arrangementZoom / 100 / blockWidth
  blockX    = (x - blockLeft + arrangementScrollX) / scale
  tick      = blockX / blockWidth * lastTick
```

`arrX` takes a **block-space** x — the modulation badges pass `tick / lastTick * blockWidth` — so the
inverse divides by `blockWidth` and multiplies by `lastTick`. It is derived from the same inputs the
draw function uses, because that lambda cannot be reached from a click handler, and drawing and
hit-testing disagreeing is this project's most reliable source of "the control is there but does
nothing".

**Verified by clicking**: the arrangement ruler at client x=900 moves the playhead to **tick 5118**,
while the notation ruler at the same x gives **5316** — different numbers from different mappings, which
is the point.

**A bug was caught before it shipped.** `WM_MOUSEMOVE` had always mapped a playhead drag through
`tickAtNotationX`, because there was only ever one ruler. With two, dragging along the arrangement ruler
would have been translated by the wrong arithmetic and thrown the playhead somewhere unrelated. The
handler now remembers which ruler the drag began on (`playheadDragIsNotation`).

**And a second, found by the same edit**: `std::max(float, int)` does not compile, so the first build
failed — while the script still printed "app relaunched", because it launched the **previous** binary
without checking the build. The launch is now gated on the build succeeding.

### 11.10.1 Three failed attempts, all from guessing coordinates

The seek test failed three times before it passed, and **none of the failures were the app's fault**:

| clicked (client) | result |
|---|---|
| (900, 72) | nothing — the arrangement ruler, which does not seek |
| (900, 485) | nothing — 89 px below the seek ruler |
| (900, 471) | nothing — 75 px below it |
| **(900, 388)** | **tick 0 -> 5316** |

The real mistake was reading **image** coordinates as **client** coordinates. `GetWindowRect` minus
`GetClientRect` gives the frame offset — here **x=16, y=39** — and the window's own screenshot includes
that frame. This project has known this since the first capture, and the note is in the working
practices: **use code-derived coordinates, not image ones.**

The fix was not more guesses but **arithmetic from the source**: `paneRects` gives
`notation.top = split + kDividerHeight` with `split = top + (bottom - top) * dividerPercent / 100`,
which with a 1424x861 client, `dividerPercent` 41, `kHeaderHeight` 60 and `kTransportHeight` 34 puts
the seek ruler at **client y 380..396**. One computed click, and it worked first time.

### 11.10.2 The drag path, exercised

`playheadDragIsNotation` was written to stop a drag along the arrangement ruler being translated by the
notation arithmetic. It was **coded and then left untested**, which is the one thing that field exists
to prevent — so the drag was run.

**Press on the arrangement ruler and drag along it:**

| x | tick |
|---|---|
| 500 (press) | 3232 |
| 1200 (drag) | **7994** |

**7994 is exactly right**: the two clicks above give 900 -> 5118 and 1200 -> 7994, a slope of **9.59
ticks per pixel**, and 5118 + 300 x 9.59 = 7995. A mapping using the notation inverse would land
somewhere else entirely, because the notation pane scales by its own `rollWidth`.

**And the release releases**: after `WM_LBUTTONUP`, moving the pointer to x=300 produced a
**byte-identical** capture — the same screenshot, so no seek happened. The identical hash is the
evidence; "it looked unchanged" would not have been.

That closes the ruler work: both rulers seek, each by its own mapping, the drag follows the ruler it
started on, the zoom buttons on the same strip still zoom, and the help says "either ruler".

### 11.10.3 Both drags, and why the slopes alone would not have proved it

The notation ruler's drag was also changed last round - it now sets `playheadDragIsNotation = true` -
and only the arrangement one had been run. Both are now exercised:

| ruler | press | drag | slope |
|---|---|---|---|
| arrangement | x=500 -> 3232 | x=1200 -> **7994** | 9.59 ticks/px |
| notation | - | x=1000 -> **6249** | 9.33 ticks/px |

Both release cleanly: after `WM_LBUTTONUP`, moving the pointer elsewhere produced a **byte-identical**
capture in each case, so no seek happened.

**The slopes are nearly the same, and that is worth being careful about.** 9.59 against 9.33 looks like
two measurements of one mapping. It is not evidence either way: both panes are about the same width and
both map the whole song across it, so a similar slope is what you would expect **even if the two
inverses were identical**. The slopes are a consistency check, not a distinctness check.

**What actually shows the two mappings differ is the same x giving different ticks**: at client x=900
the arrangement ruler lands on **5118** and the notation ruler on **5316**. Different arithmetic,
different answers - which is why `playheadDragIsNotation` has to exist at all.

## 11.11 The note drag works; Export PSF looks disabled while an edit is pending

Testing the F1 overlay's first promise, *"drag a note to change its pitch"*. It works: dragging the long
note in the notation pane upward by 38 px gave **`history 1 back / 0 fwd`** in the status bar and a
bright **Undo** button, which is the edit registering.

**But two things need recording, and neither is resolved.**

**1. `Export PSF` is drawn GREY while an edit is pending.** The same capture shows `Undo` bright and
`Redo` grey, so the app knows there is something to undo — and `Export PSF` is still dim, while
`Export WAV` beside it is bright. Pressing it **does** write `101 The Prelude_edited.minipsf`, so the
button is live: **its appearance says disabled and its behaviour says enabled.** That is worth
investigating, because a control that looks dead and works is as bad as one that looks live and does
not — which is the complaint that started the zoom-button work.

**2. The first press produced no file, a later one did.** With identical coordinates, an export against
an unedited song wrote nothing, and an export after the drag wrote 1425 bytes. The most likely
explanation is the obvious one — **an unedited song has nothing to export**, so the button is correctly
inert — but that does not fit `Export PSF` being grey *after* the edit as well, so the two observations
disagree and **the cause is not established**. What is established is that an edit followed by an export
writes a file with the edit in it.

### 11.11.1 Five fake results in one session, all PowerShell

This round produced five measurements that looked like answers and were not, and every one was a
**PowerShell shape** rather than a mistake about the application:

| what it looked like | what happened |
|---|---|
| "seven shortcuts do not exist" | grepped `VK_Z`; the code spells it `'Z'` |
| "the two exports differ" | the first export wrote no file, so the variable was empty and empty != hash |
| "the drag changed the song: YES" | `Write-Output` inside a function went into the pipeline, so the variable was an **array** of message + hash, and arrays always differ |
| "captured the status bar" | `Add-Type` failed to compile; every signature was an empty string |
| "app relaunched" | the build had failed; it launched the previous binary |

**The rule this session keeps re-learning**: make the check produce a value you can see, and confirm
that a deliberately broken input changes it. A comparison against an empty or array value is not a
comparison. `Write-Host` for messages, one value on the pipeline, and a printed hash on both sides
would have caught four of these five immediately.

### 11.11.2 Two bugs, and why the button both looked dead and worked

**The first observation was a different bug from the second, and they cancelled out.**

**Bug one: `applyModelChange` never set `dirty`.** That function is the path every
**non-length-changing** edit takes — a pitch drag, a volume change, a modulation setting. It rebuilds
and commits the undo entry, and stopped there. The **only** assignment to `dirty = true` was the last
line of the length-changing path, which inserts and deletes use. So dragging a note's pitch gave
`history 1 back / 0 fwd` and a bright Undo, while `dirty` stayed false — which is why **Export PSF was
drawn grey with an edit pending**.

**Bug two: I WAS WRONG ABOUT THIS ONE, and checking rather than assuming is what showed it.**
`hit(exportRect)` does call `exportEdited()` without a guard — but **`exportEdited` guards itself**,
at the top:

```cpp
void exportEdited() {
  if (!g_app.loaded) return;
  if (!g_app.dirty) { showStatus(tr("status.export.nothing")); return; }   // already there
```

So the greyed button never wrote anything, and there was a second bug **only in my reading**. The
handler guard I first added was a **duplicate of a condition that already existed**, and the locale key
I added duplicated `status.export.nothing`. Both were reverted.

**The audit that settled it** compared every `drawButton`'s enabled condition against its handler. Four
buttons exist — Export PSF (`dirty`), Export WAV (`loaded`), Undo (`canUndo()`), Redo (`canRedo()`) —
and `undoEdit`, `redoEdit` and `exportWav` all guard internally with their own status messages. That is
a fine pattern; it just means an unguarded handler is not evidence of a bug on its own.

**Together they read as "the button looks disabled and does nothing, then works later".** Each was a
one-line defect and neither would have been found from the other.

**Fixed:**

```cpp
void applyModelChange(const char* label) {
  rebuildFromModel();
  g_app.undo.commit(g_app.seq, label);
  g_app.dirty = true;          // was missing: non-length-changing edits were never marked
}

if (hit(g_app.exportRect)) {
  if (!g_app.dirty) showStatus(tr("status.export.clean"));   // a greyed button must not act
  else exportEdited();
}
```

**Verified both ways**: with the song unedited, clicking Export PSF writes **nothing**; after dragging
a note it writes `101 The Prelude_edited.minipsf` (1425 bytes). And the button itself goes from grey to
**green**, so appearance and behaviour now share one condition.

**The lesson is the one the zoom buttons taught**: a control's appearance and its behaviour must come
from the same condition, and neither may be inferred from the other. Here one was drawn from `dirty` and
the other ignored it, and the two errors hid each other.

**AND BUG ONE IS CONFIRMED REAL, by the case that proves it.** `applyModelChange` is called by
`transpose`, `note`, `tempo`, **`meter`**, `modulation`, `note length` and `drag note` — every one of
which left `dirty` false. Clicking the meter now turns **Export PSF green**; before the fix it stayed
grey and `exportEdited` refuse to write. A meter change was a perfectly ordinary edit that could not be
exported.

**One observation from the previous round remains unexplained** and is left standing rather than
tidied: a capture taken shortly after a note drag showed `history 1 back` with `Export PSF` grey. With
`exportEdited` guarding on `dirty`, a grey button and a successful export cannot both be true at the
same instant — so the likely reading is that the capture was taken before the edit had been committed,
but that was not established and is not claimed.

### 11.11.3 The stale-capture hypothesis is eliminated

The previous round left one observation unexplained: a capture after a note drag showed
`history 1 back` with **Export PSF grey**. With `exportEdited` guarding on `dirty`, a grey button and a
successful export cannot both be true at the same instant, so I suspected the capture itself was
returning a frame from before the edit.

**It is not.** Clicking the meter and capturing four times — immediately, after `InvalidateRect` +
`UpdateWindow`, and again after 800 ms — gives:

```
  s0  before the click                94C7A18755ED23A9
  s1  immediately after               0280280354C75109
  s2  after a forced repaint          0280280354C75109
  s3  800 ms later                    0280280354C75109
```

**The first capture after the click is already correct**, and a forced repaint changes nothing.
`PrintWindow` is not lagging, so the hypothesis is dead rather than merely unsupported.

**That leaves the round-104 observation genuinely unexplained**, and it is recorded that way. What is
known: the `dirty` bug was real and is fixed; `PrintWindow` is not stale; and the grey-with-history
state was seen once, on a build that no longer exists.

**Why record a negative result at all**: the hypothesis was the natural one and would have been easy to
assume rather than test — "screenshots sometimes lag" is true of many tools. It cost one command to
kill, and leaving it standing would have sent a future investigation down a dead end while sounding
like an explanation.

## 11.12 The reverb level is now a setting, because the right value is a guess

docs/08 8.12 records that the reverb's absolute level is an **inference**: the FF7 driver configures the
reverb when a song starts, and the emulation never reaches that code, so treating `0xEA`'s observed
10240 as full wet is a guess. The only instrument that can settle it is a listener.

Rather than pick a number and defend it, it is now editable:

```
reverbWet=100
```

A percentage of what the driver's own `0xEA` asks for. **100 is the previous behaviour**, so an existing
file is unaffected, and the file's own header explains what it is and why it might need changing:

```
# reverbWet is a PERCENTAGE of the level the driver's own 0xEA asks for. 100 is what the
# player does by default. The number it is a percentage OF is an inference rather than a
# reading - the driver sets the reverb up when a song starts, which the emulation never
# reaches - so if the reverb sounds too loud or too quiet, change this. 0 silences it.
```

**Verified three ways:**

| what | result |
|---|---|
| the setting round-trips | written as 100; edited to 0; relaunched; still 0 |
| the level is real | energy at 0% = **0.000**, 100% = 4148.991, 200% = **8297.982** |
| 0 means 0 | exactly zero, not "quiet" |

The 2x is exact, and the zero is exact, and both are asserted in `tests/spu_reverb.cpp` (74 checks, up
from 71). **That zero matters**: it is how a listener confirms that what they are hearing really is the
reverb and not something else.

**Clamped 0..400** on load, so a corrupt file cannot make the effect deafening - and 0 is allowed
rather than treated as "unset", because silencing the effect is a legitimate thing to want.

**This is the answer to an open item that could not be closed by reasoning.** The level needed an ear,
so the ear gets a control instead of an argument. Two inferences remain on the record - this one and
the downsample filter - and both are now marked as such rather than quietly treated as fact.

### 11.13 The falsification that did not falsify: the dirty flag has more than one setter

Round 105 concluded that `applyModelChange` failing to set `dirty` was a real bug, on the evidence that
a meter click marked the song dirty **after** the fix. That is not evidence — it shows the fix does not
*prevent* the flag being set, not that the flag was ever unset without it.

So it was tested properly: **the assignment was disabled and the smoke test re-run**, on the theory that
the smoke test's own export check (which clicks the meter, then Export PSF) would fail. It did not:

```
  with dirty = true disabled  ->  "export after edit  written"  ...  PASS
```

**The smoke test's earlier steps set the flag anyway.** Insert and Delete are length-changing edits and
set it on that path; the re-click of the already-open song was a no-op, so `loadSong` never cleared it.
That was diagnosed and a **real song switch** was added before the meter step, forcing a load — and the
disabled build **still passed**:

```
  with dirty = true disabled, and a forced reload  ->  "export after edit  written"  ...  PASS
```

**So there is at least one other thing in that sequence setting `dirty`**, and the meter click is not
the isolated case the last round assumed. The most likely candidate is that `cycleMeter` is itself a
**length-changing** edit — the meter lives in the sequence header, and rewriting the header moves bytes
— in which case it takes the path that always set the flag, and the earlier "confirmation" was reading
the *other* setter.

**What stands, and what does not:**

### 11.13.1 Resolved: the flag was set all along, by rebuildFromModel

The remaining question was which function those line numbers belonged to. They had moved - the file has
been edited many times since round 104, and the line I had recorded as `dirty = true` was by then
`g_app.playing = true`. Re-reading them gives the answer:

```
line  594  g_app.dirty = false;   in: loadSong            (a fresh load has no edits)
line 1039  g_app.dirty = true;    in: rebuildFromModel    <- THE setter
line 1050  g_app.dirty = true;    in: applyModelChange    <- added in round 104
line 1418  g_app.dirty = false;   in: exportEdited        (after a successful write)
```

**`applyModelChange` calls `rebuildFromModel()`, and `rebuildFromModel` sets the flag.** So the
non-length-changing path never left the song unmarked, **there was never a bug**, and the assignment
added in round 104 was a **duplicate of one that already existed** — the same shape as the handler
guard and the locale key that were added and reverted in round 105.

| claim | status |
|---|---|
| `applyModelChange` should mark the song dirty | **withdrawn.** It already did, one call deeper. |
| it was causing a visible bug | **never happened.** |
| the meter click proves it | **retracted**, and now explained: the meter edits through `applyModelChange`, which marks the flag via `rebuildFromModel`. |

**The duplicate is removed** and `applyModelChange` now says why it has no assignment. Round 105's
revert of the handler guard and the locale key was right; this is the third piece of the same
over-correction, found only because the falsification kept failing.

**THE LESSON, WHICH IS THE POINT**: two rounds of "confirmed" fixes rested on an observation — the song
was dirty after an edit — that was equally consistent with the flag having been set elsewhere. **A fix
justified by an observation it does not distinguish is not a fix.** The falsification test (disable it,
re-run, expect failure) is what settled it, and it took three attempts before the test itself was sound:
the first two passed for reasons unrelated to the thing being tested.

**The change to `tools/smoke_app.ps1` stays anyway**: forcing a real load before the export check makes
the flag's state explicit instead of accidental, which is what let this go unnoticed. It does not,
however, test what it was added to test, and that is now written down rather than assumed.

**This is the §11.4.2 mistake again, from the other side.** There, a measurement was joined to a claim
it did not support. Here, a *fix* was joined to a justification it did not support — and a fix with a
wrong reason is exactly the kind of thing that gets "confirmed" later by a test that cannot fail.

## 11.14 Opcode census: noise is used by NOTHING, so the noise gap is closed

`psfinfo --histogram FF7PSF` over all 90 songs. This is a direct count, not an estimate, and for the
opcodes this file has been listing as "decoded but not synthesised" it settles the matter:

| opcode(s) | meaning | occurrences in 90 songs |
|---|---|---|
| `0xAC` `0xC4` `0xC5` `0xCE` `0xCF` | NoiseClock, NoiseOn, NoiseOff, NoiseOnDelay, NoiseDelayToggle | **none — absent** |
| `0xD2` `0xD3` | PitchModOnDelay, PitchModDelayToggle | **none — absent** |
| `0xC6` / `0xC7` | PitchModOn / PitchModOff | **1 / 1** |
| `0xDD` / `0xDE` | VibratoDepthFade / TremoloDepthFade — **RESOLVED**, see 11.4.1 | **14 / 14** |

**Noise appears in none of the 90 songs.** The synthesis was never missing anything on this material,
and "noise is decoded but not synthesised" should stop being carried as an open item — it is not a gap,
it is unused. That is worth stating plainly because it had been repeated for many rounds as though it
were a defect.

**Pitch modulation appears in exactly one song: `214 J-E-N-O-V-A`**, whose `PitchModOn` sits at
`+0x130C` on tick 2304 alongside `VibratoDepth 15`, `Expression 88`, `Octave 6` and `SlurOn`. One song
in 90, and a recognisable one, so it is worth doing eventually — but it is a much smaller thing than
the open-work list implied.

**`0xDD` and `0xDE` are always paired, 14 and 14**, and combined with the operands recorded in
[08-playback-fidelity.md](08-playback-fidelity.md) §8 as **`(36, 0)` in every event**, that pairing is
a third piece of evidence that they are **depth fades**: a fade is started and then stopped, and its
operands are a from → to range rather than a duration. **Resolved** — see §11.4.1.

**And a lesson about the shape of the list**: "decoded but not synthesised" reads like a defect, and two
of the three items under it cost nothing at all. A census took one command and would have said so many
rounds ago. **Impact is a measurement, and it belongs next to a limitation before that limitation is
scheduled as work.**

## 11.15 The depth fades are implemented, and the count that nearly sent me the wrong way

**`0xDD`/`0xDE` now apply.** The decoder had always named and emitted them; the **Player** ignored them,
so a vibrato asked to decay held at full depth for the whole note. Every occurrence in the collection is
`length 36, target 0` and is preceded by a maximum depth:

```
+0xCCF   op B5  VibratoDepth        tick 3120  value 127
+0xCD1   op DD  VibratoDepthFade    tick 3120  length 36  target 0
+0xCD8   op B9  TremoloDepth        tick 3120  value 120
+0xCDA   op DE  TremoloDepthFade    tick 3120  length 36  target 0
```

A strong vibrato that settles as the note is held. **The operands are `length` and `target`** — a raw
length of 0 meaning 256, exactly like the `0xA9`/`0xAB` fades that were already handled — and the
implementation is a mirror of that case, emitting a run of instant depth values rather than adding a
ramp to the audio path.

**All 14 events are in ONE song, `408 Hurry, Faster!`**, not spread over four as §11.14 implied; the
earlier per-song counts were counting hex digits in addresses.

### 11.15.1 The count that nearly sent me the wrong way

Before writing any of this I measured, and the census printed:

```
  0xA9      7603
  0xA9      7603  Unknown
```

I read that as **`ExpressionFade` — 7603 events — unimplemented**, and began writing it up as the
biggest fidelity gap found in many rounds. It was wrong on both halves:

1. **`0xA9` is implemented**, in the `0xA9`/`0xAB` fade case, and always has been.
2. The second row is a **different opcode** the histogram could not name, printed without a name.

**And the "0 of 90 songs" that went with it was a misuse of the tool**: `--histogram` takes a
**directory**, and I passed it a **file**, so it reported nothing for every song in the loop and I read
the empty result as "absent". A command that answers a question it was not asked, in the shape of an
answer, is the same failure as the five fake results in §11.11.1 — and it was caught only by opening the
code to see how the fade was handled before claiming it was not.

**The check that settled the real work** is in `tests/playback_window.cpp`, and it was falsified:
disabling the new case gives **0 of 264600 samples changed** and a failure. With it, 54662 samples
change, the first at frame 49382 — **1.12 s**, against a fade placed at tick 96, which is 2 beats, which
at 120 BPM is **1.0 s**. The measurement lands where the arithmetic says it should.

### 11.15.2 The tool was right, and I misread it twice

§11.15.1 blamed `--histogram` for silently reporting nothing when handed a file. That was wrong. Run
without a filter it had been saying this, ninety times, and returning the skip code:

```
SKIP: fixture directory does not exist: FF7PSF\101 The Prelude.minipsf
exit code: 3
```

**The tool was correct throughout.** I had piped it through `Select-String`, so the SKIP line never
matched the pattern, and I read the empty result as "absent". Then, when checking the fix, I measured
the exit code **through another pipeline** and reported `3` for a successful run — the real value is
`0`. **The same mistake twice in one round: reading a filtered view as though it were the output.**

**One real improvement came out of it anyway.** The message said "fixture directory does not exist"
whether the path was missing or was a **file that plainly exists**, and that wording sent me after a
nonexistent-file theory. All four directory-taking modes now distinguish the two:

```
error: expected a DIRECTORY but this is a file: FF7PSF\101 The Prelude.minipsf
      These modes census a whole collection - pass the FOLDER, not one song.
      A skipped gate is not a passing gate.
```

verified against a real file, a missing path, and a real directory — the last of which still censuses
90 songs and exits 0.

**THE RULE THIS ADDS**: filtering a command's output is a transformation, not a reading. `Select-Object`,
`Select-String` and `-First N` all hide what they do not match, and an empty filtered result is
indistinguishable from a command that said nothing. When a result is going to become a claim, look at
the **exit code** and at the **unfiltered output**, in the same command that produces them.

## 11.16 A real gap list, after two wrong ones

The open-work list has twice carried items that were not gaps (§11.14: noise, used by nothing;
§11.4.1: `0xDD`/`0xDE`, already answered elsewhere). So the obvious question is **which opcodes genuinely
do nothing**, and it took three attempts to ask it correctly.

**Wrong method 1: compare the Player's `case` labels against the census.** That produced 28 "unhandled"
opcodes led by `0xA6`/`0xA7` OctaveUp/Down at 8639 and 8496 events. **All of them are handled — by the
decoder**, which folds octave changes into the note's key before the Player ever sees a note. `case`
labels describe where the PLAYER acts; they say nothing about whether an event reached the audio by
another route. Checking only because the numbers looked too large to be true is what stopped this
becoming a fabricated work list.

**Wrong method 2: trust one example.** `0xD0`/`0xD1` Legato are not in the Player's switch either, and
they are the user's own requested feature — but they are consumed at `akao_seq.cpp:227`, in the duration
rule (`if (!slur && !legato) duration -= 2`). Handled.

**The method that works: find opcodes mentioned exactly once in `core/`** — that single mention is the
opcode TABLE entry, and a name with no consumer anywhere. Every opcode's mentions were counted across
`core/`, and the list below is the ones with one mention, ranked by how many events they represent:

| opcode | name | events | what it would do |
|---|---|---|---|
| **`0xA4`** | **PitchSlide** | **164** | glide the pitch — **the largest real gap** |
| `0xF7` | OverlayVolumeBalanceFade | 85 | fade an overlay voice's balance |
| **`0xD8`** | **Tuning** | **59** | a detune offset |
| `0xF6` | OverlayVolumeBalance | 23 | set an overlay voice's balance |
| **`0xBC`** | **PanLfo** | **20** | modulate the pan |
| `0xBD` | PanLfoDepth | 15 | its depth |
| `0xF4` / `0xF5` | OverlayVoiceOn / Off | 5 / 5 | a second voice on the same channel |
| `0xC6` / `0xC7` | PitchModOn / Off | 1 / 1 | the `214 J-E-N-O-V-A` effect |
| `0xF9` | AlternateVoiceOff | 1 | |

**This is the first list in this document where every entry is a measurement rather than a suspicion**,
and it is a very different list from the two that came before it. `PitchSlide` at 164 events did not
appear in either wrong version, and 27 of the 28 entries in the first version did not survive.

**The general lesson, which is §11.14's applied to method rather than to content**: a gap list is only
as good as the definition of "unhandled" behind it. "The Player has no case for it" and "nothing consumes
it" are different claims, and only the second is about the audio.

## 11.17 `0xA4` PitchSlide: implemented

`0xA4` is the largest entry on the §11.16 gap list — **164 events across 12 songs** — and it is now
fully specified even though it is not implemented:

```
+0x12DA  op A4  PitchSlide  tick 2118  length 42  semitones 12
+0xA38   op A4  PitchSlide  tick 962   length 4   semitones 1
+0xBDD   op A4  PitchSlide  tick 3356  length 8   semitones 65
```

**Operands: `length` in ticks, `semitones` signed.** The common shape is `length 42, semitones 12` — a
full octave — in `102a`, `102b` and `416 One-Winged Angel`; `103 Mako Reactor` uses `length 4,
semitones 1`. The operand is **signed**: `108` has `-5` and `312` has `-24`, so reading it unsigned
would glide up by 232 semitones where the song asks for two octaves down.

The implementation is a **mirror of the 0xDD/0xDE depth fade**, which is already in place: emit a run of
instant `PitchSlide` cues carrying the offset in sixteenths of a semitone, and multiply
`voiceBasePitch_` by `pow(2, semitones/12)` in the same block that computes the vibrato ratio. An
`int8_t` read gives the sign.

**IT IS NOW IMPLEMENTED — and the first attempt's diagnosis was wrong.**

The first attempt was reverted with the explanation that the test fixture "never entered the cue loop"
because of the early return at `if (elapsedFrames_ >= totalFrames_)`. **That was not the cause.** The
fixture was measured directly:

```
TRACE render: frames=264600 elapsed=0 total=220500 window=176400 cues=12
```

**`total = 220500` frames — a perfectly good window**, and `cues=12` is the `sustainedSequence(0xB4)`
base. The early return never fired.

**The real cause was that there are THREE switches a cue kind has to be registered in, and the first
attempt edited two of them:**

| line | switch | what it drives | first attempt |
|---|---|---|---|
| 779 | `applyModulationCue` | the state change itself | added |
| **1055** | **`apply()`** | **the LIVE render path** | **MISSING** |
| 1156 | `resetToFrame` | the seek/replay path | added |

`resetToFrame` looked like the live path — it has a cue loop, a cursor and a `switch (cue.kind)` — but
it runs on seek. The render path is far away, in `apply()`, reached from

```cpp
while (nextCue_ < cues_.size() && cues_[nextCue_].frame <= current) { apply(cues_[nextCue_]); }
```

**So the cue was built, dispatched into the seek path, and never applied while playing** — which is
exactly the symptom: emitted, never applied.

**Verified, and falsified.** With the case in all three places, `tests/playback_window.cpp` reports
**160912 of 264600 samples changed, first at frame 44618** — 1.01 s, against a slide placed at tick 96,
which is two beats, which at 120 BPM is 1.0 s. With the `applyModulationCue` case disabled it reports
**0** and fails. 72 checks pass.

**The lesson is a design one**: a new cue kind must be registered in three switches, two of which are
easy to mistake for each other, and nothing in the type system says so. The opcode table has one entry;
the cue machinery has three.

### 11.17.2 Two traces that lied, in the same investigation

Both trace instruments built in this round failed for the same reason as §11.15.2 — a filter that
discards output is not a measurement:

1. **A throttled trace**: `if (++traceCount <= 3 || traceCount % 200 == 0)`. The player being
   investigated was the **fourth** constructed in the test binary, so its calls were silently dropped
   and the trace appeared to show the loop never running.
2. **A trace in the wrong place**: the `REACHED` marker was put in the `resetToFrame` loop — the
   switch that *dispatches* the cue — so it correctly printed nothing while playing, and was read as
   "the cue never arrives" when it meant "this is the seek path".

Unthrottled traces at the emission point, the dispatch point **for each switch separately**, and the
application point is what finally showed `EMITTED: 1, APPLIED: 0` and named the missing line.


### 11.17.1 The instrument that hid the answer

The trace added to find this printed only the first three calls and every two-hundredth after that:

```cpp
if (++traceCount <= 3 || traceCount % 200 == 0) { ... }
```

The run being investigated was the **fourth** player constructed in the test file, so its calls were
silently dropped and the trace appeared to show the loop never running. Removing the counter and
printing every call is what showed only **one** cue loop in the whole run — `index=0 of 12` — and that
the 68-cue player's was not among them.

**This is §11.15.2 again, from inside the tooling**: a filter that discards output is not a
measurement. A trace is a measurement, and a trace with a throttle is a trace that lies about the one
case you added it for. The cost was most of a round.

**Next time**: the fixture must set a playback window (or be checked to produce a non-trivial
`totalFrames_`) before any effect that lands later than tick 0 can be tested at all. That is the
prerequisite, and it is the thing to establish first.

### 11.17.3 The omission is now a compile error, because /W4 does not include C4062

`0xA4` was lost for a round because a new `CueKind` was missing from one of three switches, and **nothing
said so**: no warning, no wrong number, no crash. A cue that is emitted and never applied is invisible to
every test except one that measures the audio.

The first instinct was that the compiler should have caught it. It should have — **and it doesn't**:

```
$ cmake --build build        # with PitchSlide removed from apply()
build exit: 0
warning lines: 0
```

**MSVC's C4062, "enumerator not handled in switch", is not enabled by `/W4`.** It has to be asked for.
So it is now asked for, as an **error**:

```cmake
target_compile_options(akseq_core PRIVATE /W4 /permissive- /we4062)     # MSVC
target_compile_options(akseq_core PRIVATE ... -Werror=switch)           # GCC/Clang
```

**Verified by falsification** — removing `CueKind::PitchSlide` from `apply()` now gives:

```
error C4062: enumerator 'akseq::play::Player::CueKind::PitchSlide' in switch of enum
             'akseq::play::Player::CueKind' is not handled
build exit: 2
```

naming the enumerator and the line. **The class of bug that cost a round cannot recur silently.**

**One thing had to be handled**: `applyModulationCue`'s switch is **partial by design** — only
modulation cues reach it — so it keeps its `default:` and is deliberately excluded. Removing that
default as well produced a wall of errors about `Program`, `Adsr`, `Drum` and the notes, which is the
compiler being right about the wrong switch. The two switches that must be exhaustive are `apply()` and
`resetToFrame()`, and those are the two the flag now guards.

## 11.18 The gap list ranked by IMPACT, which is not the same as by count

§11.16 ranked the unhandled opcodes by **how many events they carry**. That is a proxy, and this round
measured what the events actually do — operands, and which songs they occur in. Two entries move a lot.

### 11.18.1 The entire overlay-voice feature is ONE song

| opcode | meaning | events | songs |
|---|---|---|---|
| `0xF4` / `0xF5` | OverlayVoiceOn / Off | 5 / 5 | **one** |
| `0xF6` / `0xF7` | OverlayVolumeBalance / …Fade | 23 / 85 | **one** |

**All 118 events are in `104 Anxious Heart`.** Nothing else in the collection uses the feature at all.
The opcode is `OverlayVoiceOn primary 84 secondary 83` — a second articulation layered onto the same
channel — so what that one song is missing is a **whole additional voice**, which is the largest
remaining audible difference in the set. It is also a much smaller job than "support overlay voices"
sounds, because there is exactly one song, five on-events, and the balance fades are the same
run-of-instant-values shape as every other fade here.

### 11.18.2 PanLfo is four songs, not everywhere

| opcode | meaning | events | songs |
|---|---|---|---|
| `0xBC` / `0xBD` | PanLfo / PanLfoDepth | 20 / 15 | **4** |

`104`, `209`, `316`, `322` — with `rate 12, type 1` and `value 5`. A panning LFO, and `0xBC`'s shape
carries a rate and a type, so this is the modulation machinery again rather than a new mechanism.

### 11.18.3 Tuning is 59 events that probably do nothing audible

| opcode | meaning | events | songs |
|---|---|---|---|
| `0xD8` | Tuning | 59 | 19 |

The operands are **255, 254, 253, 252, 251** and **1, 0**, with outliers 60 and 196 — i.e. a **signed
fine detune** clustering at ±1. The unit is not established, but the magnitude bounds the effect
whatever it is: even the largest value, 60, is 60 parts in 65536 if it is a fraction of the SPU's 16.16
pitch register — **0.09 cents.** The whole opcode is a sub-cent detune.

**So the honest ranking is not the count ranking.** By count, `Tuning` (59) outranks `PanLfo` (35) and
the overlay voice looks like four separate items. By what a listener would hear:

| remaining gap | events | songs | likely audible |
|---|---|---|---|
| **overlay voice** (`0xF4`–`0xF7`) | 118 | **1** | **a missing layer — the biggest** |
| **PanLfo** (`0xBC`/`0xBD`) | 35 | 4 | auto-panning |
| PitchMod (`0xC6`/`0xC7`) | 2 | 1 | real, one event |
| Tuning (`0xD8`) | 59 | 19 | **sub-cent — effectively none** |

**Every number here reconciles with `psfinfo --histogram`** (F4 5, F5 5, F6 23, F7 85, BC 20, BD 15),
which is the check that the per-song scan is not inventing or losing events — the mistake §11.14 made.

**This is §11.14's lesson applied one level deeper.** There, an unmeasured limitation looked like a
defect. Here, a *measured* one is ranked by event count when the question a listener asks is "how much
of the music would change". Those are different numbers, and only the second one decides what to do
next.

## 11.19 A third method for "unhandled", and the third one to over-count

§11.16 listed the unhandled opcodes by counting how many times each was mentioned in `core/` — an
opcode mentioned exactly once is a table entry with no consumer. That missed things, so this round did
it the other way: **every control opcode whose census count is non-zero, checked for a `case 0xNN:`
anywhere in `core/src`.**

**15 opcodes have no `case` at all, carrying 765 events between them** — a far more complete
enumeration than before. And it over-counts in exactly the same way:

| opcode | name | events | why it is not a gap |
|---|---|---|---|
| `0xA0` | END | 154 | the end-of-track marker; the decoder stops on it |
| `0xFD` | TIME_SIGNATURE | 193 | consumed — the app's meter reads it |
| `0xFE` | MEASURE | 150 | a bar marker, consumed structurally |

So **three attempts, three over-counts**, each by a different route: "the Player has no case" counted
the decoder's work as missing; "mentioned once" counted a mention in a comment as consumption; "no
`case` anywhere" counts structural markers as unhandled. The only sound test is tracing each opcode to
whatever consumes it, and none of these three is that test.

**What the method DID find is worth having.** Two opcodes the earlier lists missed entirely:

| opcode | name | events | songs |
|---|---|---|---|
| **`0xF8`** | **AlternateVoiceOn** | **48** | **18** |
| **`0xC0`** | **TransposeAbs** | **5** | 1 (`103 Mako Reactor`) |

`0xF8` is the larger oversight: **48 events across 18 of the 90 songs**, more than `0xF6` (23), `0xBC`
(20) and `0xBD` (15), which the previous list *did* carry. It belongs to the same voice-layering family
as the overlay voice, and it is now the biggest single item on the honest list.

### 11.19.1 `0xC0` transpose implemented, and it was missing entirely

The Player applied **no transpose at all**. `103 Mako Reactor` uses it five times as a reset:

```
+0xA21  op C0  Transpose   tick 768  value 0      <- loop start
+0xA23  op C8  LoopStart   tick 768
+0xA24  op 2C  Note        key 16
+0xA25  op C9  LoopUntil   tick 960
+0xA29  op C0  Transpose   tick 960  value 255    <- -1, after the loop
```

**Signed semitones** — `255` is `-1` read as a signed byte — which is the same quantity `0xA4` glides
towards, so it shares that state and that cue rather than duplicating them. Implemented as eight lines
in the cue builder and nothing else, because the three switches that dispatch `PitchSlide` were already
carrying it.

**Verified, and the test proved itself first**: with the case missing the check reported **0 of 264600
samples changed** and failed; with it, **162620 changed** and 73 checks pass.

### 11.19.2 What the reference implementation confirms

VGMTrans' `AkaoSeq::LoadEventMap` settles several things this project had inferred:

- `0xFD`/`0xFE` are `TIME_SIGNATURE`/`MEASURE`, and `0xA0` is `END` — matching this decoder.
- `0xF4`–`0xF9` are the voice-layering family: `OVERLAY_VOICE_ON/OFF`, `OVERLAY_VOLUME_BALANCE(+_FADE)`,
  `ALTERNATE_VOICE_ON/OFF`.
- `0xD8`/`0xD9` are `TUNING_ABS`/`TUNING_REL` — **absolute**, which is what the sub-cent argument in
  §11.18.3 assumed.
- `0xDF` is `PAN_LFO_FADE`, and the census shows it never occurs.
- **The whole overlay family is `VERSION_1_0` only.** For `VERSION_1_1` and later those opcodes are
  `UNIMPLEMENTED`. FF7 is `VERSION_1_0`, which is why they appear here at all — and it means they
  cannot be validated against any later game.

## 11.20 The reference, read properly — and the overlay family is a no-op

The VGMTrans source was **downloaded and read** (`Invoke-WebRequest` into `scratch/ref/`, gitignored,
never committed — D9). One download, and it settled in a minute what two rounds of inference had got
wrong.

### 11.20.1 `0xF8`'s operand is a RELEASE RATE — both of my guesses were wrong

```cpp
case EVENT_ALTERNATE_VOICE_ON: {
  const u8 rr = readByte(curOffset++); // 0-127
  auto desc = fmt::format("Release Rate: {}", rr);
```

I had measured the operands (12 and 14), noticed the values repeat across different songs, and
concluded it must be a **program index**, not a track index. **It is neither.** It is a release rate —
and 12 and 14 sit squarely in the FF7 ADSR release-rate range (5..18), so the data was consistent with
the right answer while supporting the wrong one.

**The lesson is not subtle**: a value pattern that is *consistent with* a hypothesis is not evidence
for it, and where a reference implementation exists, reading it beats inferring from numbers. Two
rounds of "impact is a measurement" produced a confident, wrong answer that one download corrected.

**What `0xF8` DOES is still unknown**, because the reference does not implement it either — it logs
"Alternate Voice On" as `Type::Misc` and stops. So implementing it would be **original work needing
its own evidence**, not a port. A plausible reading — a second voice per track so consecutive notes do
not cut each other off, which is precisely the user's item (2) — is recorded here **as a hypothesis**
and nothing more. The test that would settle it: find a track in one of the 18 songs where two notes
overlap or abut and hear whether the second currently truncates the first.

### 11.20.2 The overlay family would change NOTHING, and that closes it

```cpp
case EVENT_OVERLAY_VOICE_ON: {
  const u8 artNum  = readByte(curOffset++);  // "Program Number for Primary Voice"
  const u8 artNum2 = readByte(curOffset++);  // "Program Number for Secondary Voice"
  addProgramChangeNoItem(artNum, false);     // only the primary is applied
```

The reference applies a **program change to the primary** and **ignores the secondary entirely**. And
in `104 Anxious Heart` — the only song using it — the primary is **already** what the preceding
`ProgramChange` set, in all five events:

```
+0x45  op A1  ProgramChange    value 84
+0x51  op F4  OverlayVoiceOn   primary 84  secondary 83
```

**So porting the reference faithfully would be a no-op**, and the only thing that would be heard is the
secondary voice, which is beyond the reference. `0xF6`/`0xF7` (the balance and its fade) are the same:
they mix primary against secondary — `primary_percent = (127 - balance) * 100 / 256` — so with no
secondary implemented they have nothing to mix.

**The overlay item is therefore CLOSED**: 118 events, one song, and every part of it is either already
in effect or unimplemented upstream. It was carried in §11.16 and §11.18 as the largest remaining
audible gap. It is not a gap; it is a feature whose audible half does not exist in the reference
implementation, and whose documented half is already true here.

**That is the third item this stretch to dissolve on inspection** — after noise (§11.14, used by no
song) and `0xDD`/`0xDE` (§11.4.1, answered in another doc) — and the first where the answer came from
the reference rather than from our own data.

## 11.21 PanLfo implemented, and the reference has now corrected two inferences and confirmed three

`0xBC`/`0xBD`/`0xBE` are implemented. The reference gave the shape exactly:

```cpp
case EVENT_PAN_LFO: {
  const u8 raw_rate = readByte(curOffset++);   // 0 -> 256
  const u8 type = readByte(curOffset++);       // 0-15 LFO shape
case EVENT_PAN_LFO_DEPTH:  const u8 depth = readByte(...);
case EVENT_PAN_LFO_OFF:
```

**Two operands, not three.** `0xB4`/`0xB8` carry `delay, rate, type`; `0xBC` carries `rate, type` and
no delay. Reading three would have consumed the next opcode as an operand, so this is the kind of thing
that has to be looked up rather than inferred.

**Three inferences confirmed by reading it:**

| inference | reference | this build |
|---|---|---|
| vibrato depth: bit 7 picks the range | "15/256 scale, approx 50 cents" / "1/1 scale, approx 700 cents" | 49.6 / 694 cents at maximum |
| `0xC0 TransposeAbs` is signed | `const s8 key = readByte(...)` | `static_cast<std::int8_t>(e.raw[0])` |
| `0xF4` overlays a secondary voice | only the primary is applied | nothing needed — see §11.20.2 |

**And one thing it does not give, which is the one that matters here**: `EVENT_PAN_LFO_DEPTH` reads a
bare `depth` with **no scale**. The observed depths in the FF7 set are **5 and 8**, so the mapping
decides whether this effect is audible at all. Pan is measured in exactly one unit in this format —
`0xAA`'s 0..127 — so that is what is used, and it is recorded as an **inference** rather than presented
as a reading. At depth 5 it is a slight swing either way.

**It gets its own rate, shape and start** rather than sharing `rateHz`/`startSeconds`. Vibrato and
tremolo *do* share those, which is a pre-existing defect: a track using both takes whichever came last
for the rate, and a later tremolo restarts the vibrato's LFO phase. A third modulator should not
inherit that, so it does not. **The shared pair is left as a known issue** rather than quietly widened.

### 11.21.1 The compile-time guard paid for itself already

Three new `CueKind`s had to be registered in three switches. **The build passing is now proof that they
were** — `/we4062` (added in §11.17.3) turns a missing enumerator into an error, so the successful build
certifies exhaustiveness and no manual audit is needed. That is exactly what the round that added the
flag was for.

**Verified and falsified**: `123704 of 264600 samples changed` with the pan block present; **0 and a
failure** with it disabled; restored, 74 checks pass.

### 11.21.2 What reading the reference has been worth

Two rounds, one download. It has:

- **corrected two** confident wrong inferences — `0xF8`'s operand (a release rate, not a program) and
  the entire overlay family's significance (a no-op);
- **confirmed three** others exactly — the vibrato depth rule, `0xC0`'s signedness, and `0xBC`'s arity;
- and **bounded one** — PanLfo, where the one undefined quantity is also the one that decides the
  effect's size.

Reading beat inferring on every count. The download is one command; the inferences took rounds.

## 11.22 Vibrato and tremolo shared ONE wave — not just a rate

§11.21 recorded that vibrato and tremolo share `rateHz` and `startSeconds`, and left it as a known
issue. Looking at the render to fix it showed the defect was **larger than the note said**:

```cpp
const bool isTremolo = m.tremolo && !m.vibrato;   // both armed -> FALSE
const LfoForm* form = lfoForm(isTremolo ? m.tremoloShape : m.vibratoShape);
const double phase = since * m.rateHz * loopLength;
const double wave = ...;                          // ONE wave, used for pitch AND volume
```

With **both** armed, `isTremolo` is false, so the tremolo took the **vibrato's shape, rate and phase**
— and the single `wave` drove both the pitch and the volume. The two modulators were locked together,
which is worse than sharing a number.

**Not a rare overlap.** `psfinfo --modulation` measures 1114 spans across 90 songs — 1089 vibrato, 25
tremolo — and **1043 of them never turn off**. Once a vibrato is armed it stays armed for the track, so
any later tremolo on that track inherited it. Rates used: 1 (1071 times), then 3, 2, 20, 10 and 11, so a
tremolo at 20 Hz drove a 1 Hz vibrato at 20 Hz.

**There was a second defect in the same block**: one early `if (since < 0.0) continue` gated the whole
TRACK on the vibrato's delay, so a tremolo or pan LFO already running was skipped while an unrelated
vibrato was still waiting.

**Fixed**: each modulator keeps its own rate, shape, start and wave, and the delay is per modulator. The
PanLfo added in §11.21 already had its own, so the three are now consistent.

### 11.22.1 Two versions of the check passed while proving nothing

The first test counted peaks in the amplitude envelope: **69 wobbles in the broken build, 74 in the
fixed one**. That is noise, and it would have passed. The falsification is the only reason this was
noticed — a check that cannot tell the broken build from the fixed one is worse than no check, because
it reports success.

The second attempt gave the vibrato shape 6 and the tremolo shape 1, and the falsification **still**
refused to fail: shape 6 is a fast ramp, so the shared wave wobbled the volume about as often as the
tremolo's own wave. The test now gives **both the same shape**, so the only thing that differs is the
rate.

What replaced peak counting is two DFT bins of the envelope — one number per rate, and a ratio that
answers the question:

| build | 25 Hz | 1 Hz | ratio |
|---|---|---|---|
| fixed | **692.35** | 180.92 | **3.8** |
| shared wave (the bug) | **17.50** | 658.22 | **0.03** |

A forty-fold swing in the 25 Hz bin. That is a measurement.

**Three times this session a test has passed while proving nothing**, and every time falsifying it is
what caught that — the smoke test's unread listbox selection (§11.13.1), the `0xDD` check that needed
the case absent, and now two versions of this one. The habit of disabling the thing and expecting
failure is the single most productive thing in this document.

## 11.23 `0xD8` Tuning implemented — and §11.18.3 was wrong about it by a factor of sixty

§11.18.3 dismissed Tuning as inaudible:

> even the largest value, 60, is 60 parts in 65536 if it is a fraction of the SPU's 16.16 pitch
> register — **0.09 cents.** The whole opcode is a sub-cent detune.

**That is wrong, and it was wrong in the unit rather than the arithmetic.** The reference records the
range directly:

```cpp
case EVENT_TUNING_ABS:
  // signed data byte.  range of 1 octave (0x7F = +1 octave, 0x80 = -1 octave)
```

**128 units to an octave**, so `60` is +0.47 octave — **about +5.6 semitones**, not 0.09 cents. The
figure was off by a factor of sixty, and it was produced by assuming the byte fed the pitch register
without checking what the driver does with it.

**It is now implemented**, as a separate `tuning` field rather than folded into `pitchSlide`: transpose
and tuning are independent registers in the driver, so a `0xC0` transpose reset must not wipe out a
detune. 59 events across 19 of the 90 songs.

### 11.23.1 A check that verifies the UNIT, not just that something moved

"Did the audio change" would have passed for the right unit, the wrong unit, and the old sub-cent
assumption alike. So the check measures the **pitch**:

| build | zero crossings | pitch ratio |
|---|---|---|
| implemented, divide by 128 | 1569 → 2159 | **1.376** (predicted 1.384) |
| the §11.18.3 assumption, divide by 65536 | 1569 → **1569** | **1.000** |

**The falsification reproduces the old claim exactly**: "effectively none" is literally a ratio of
1.000. A dismissal and a working implementation are now distinguishable by a number.

### 11.23.2 The reference disagrees with itself on the negative half

Its comment says `0x80` is −1 octave; its code divides negatives by 256, which would make it −0.5. The
magnitudes that occur in the FF7 set cannot separate the two, so the **documented** range is used —
symmetric, divide by 128 — and the discrepancy is recorded rather than silently picked.

### 11.23.3 What reading the reference has now done, in four rounds

| round | what the reference did |
|---|---|
| 122 | **corrected** `0xF8`'s operand (a release rate, not a program) |
| 122 | **dissolved** the overlay family (a no-op) |
| 123 | **confirmed** the vibrato depth rule, `0xC0`'s signedness, `0xBC`'s arity |
| 124 | — (found a larger bug than the note recorded) |
| **125** | **reversed a dismissal** — Tuning is audible, not sub-cent |

**Five times, and one of them was a conclusion this document had already written down and believed.**
The download is one command. The wrong conclusion survived several rounds of measurement because
measuring cannot correct a wrong *unit* — only reading can.

**`0xC6`/`0xC7` are "FM (Pitch LFO) On/Off"**, and the reference logs them without implementing them,
so they remain beyond it along with `0xF8`.

## 11.24 Does it reach the real songs? A sweep with a control

Every test for the synthesis work uses a **synthetic** sequence, so they prove the machinery and say
nothing about the wiring. `0xD8` is the newest feature and the one whose unit was wrong for several
rounds, so it was worth asking directly: **does removing it change any real song?**

**Method.** Render all 90 songs to a WAV (8 s, `noloop`), hash each, delete it; then disable the feature,
rebuild, and repeat. ~4.5 s per pass.

**The control comes first, and it is not optional**: the same build swept twice gave **0 differences out
of 90**. Without that, any difference could be nondeterminism, and the result would be worthless.

**Result**: removing `0xD8` changes the audio of **11 of 90 songs**.

| group | songs |
|---|---|
| min `0xD8` tick **0**, audio changed | **11** — 101, 103, 117, 121, 122, 202, 213, 309, 311, 318, 321 |
| min tick 0, audio unchanged | 5 — values of ±1–2 units, or the track is not audible in the window |
| min tick **> 0** | **5 — every one unchanged** |

**Every song with its first event beyond the window is unchanged, and every changed song has one at tick
0.** The five that are unchanged despite a tick-0 event are inferred to be a small value (0.09–0.19
semitones) or a track that has not entered yet; that part is an explanation rather than a measurement,
and is marked as one.

### 11.24.1 Two measurement mistakes on the way, both mine

**1. The reconciliation table was sorted by the wrong thing.** It listed the first `0xD8` **by byte
offset** and called it the first in time, which made `103 Mako Reactor` look like a contradiction — an
8-second window appearing to respond to a tick-3072 event. Sorting by the **minimum tick** shows `103`
has an event at tick 0 as well. The anomaly was in the table, not the audio.

**2. The first sweep silently produced nothing.** `Write-Output` inside a PowerShell function goes into
the **pipeline**, so the caller received an array of the log message and the hashtable rather than the
hashtable — and `$base.Count` was 2. **This is the same trap as §11.11.1**, ten rounds after it was
written down. `Write-Host` for messages, one value on the pipeline.

Also: the build failed once with `LNK1104: cannot open app\akseq.exe` because the running app held the
lock — the trap this project has documented since round 60 and which still catches me.

### 11.24.2 Why this belongs in the routine

The `0xA4` and `0xDD` rounds both ended with code that compiled, passed a synthetic check, and did
nothing at all in practice — one lost a cue to a missing switch, the other had its cue filtered out. A
synthetic test cannot see either. **This sweep can**, in ten seconds, and it produces a list of songs
rather than a yes.

It is worth keeping as a tool. The synthetic tests still matter — they isolate and they are fast — but
the question "did this reach the music" needs the music.

## 11.25 The sweep is now a tool, with the control built in

`tools/impact_sweep.ps1` — four commands:

```
pwsh tools/impact_sweep.ps1 control        # sweep the SAME build twice: MUST report 0
pwsh tools/impact_sweep.ps1 save    before # sweep now, keep it
... make a change, rebuild ...
pwsh tools/impact_sweep.ps1 compare before # which songs' audio actually changed
pwsh tools/impact_sweep.ps1 list           # saved sweeps
```

`control` **exits 1** if the render is not deterministic, because without that check a difference could
be nondeterminism and every comparison against it would be worthless. A full 90-song pass takes about
four seconds, so the control costs nothing.

**The PowerShell trap is designed out.** Every message goes through `Write-Host` and exactly one value
goes on the pipeline, with a comment saying why — `Write-Output` inside a function returns through the
pipeline, which is how a sweep once reported a count of 2 instead of 90 (§11.24.1). That trap has now
cost two rounds; it should not cost a third.

**Verified, and falsified:**

| run | result |
|---|---|
| `control`, twice on the same build | **0 of 90** |
| `compare` against its own baseline | **0 of 90** |
| `0xD8` disabled, then `compare` | **11 of 90** |
| restored, `compare` again | **0 of 90** |

The eleven songs it named are **the same eleven** as §11.24's hand-run sweep, song for song — the same
answer through a different code path, which is the most useful thing a second implementation can do.

**This belongs in the routine for every synthesis change from now on.** The synthetic tests stay: they
are fast, they isolate, and they can be falsified by disabling one thing. But "did this reach the
music" needs the music, and it now costs four seconds to ask.

## 11.26 The instrument database, first half: the names reach the app

The user is transcribing the 1998 PC port's articulation names by hand — 34 of the 93 are done — and
until now the app had **nowhere to put them**: it has only ever shown the articulation NUMBER, and never
asked for a name file at all.

**`akseq::config::InstrumentNames`** reads the flat `{"<index>": "<name>"}` object that
`tools/sample_namer.py` writes, and the header now shows the **selected** track's instrument as
`<number>  <name>`.

**Where the file lives, and why**: `names.json` in the **bank's own directory**, not the repository.
The names describe a particular bank — a different one would need different names — so they belong
beside it. `FF7PSF/` is gitignored, so the user's transcriptions are not committed by construction
rather than by remembering (D9).

**A MISSING NAME IS NOT AN ERROR.** 62 of 93 are unnamed, so every label falls back to the number, and
an unnamed articulation reads exactly as it did before this existed. The field is dimmed when unnamed,
which makes "named" and "not named yet" distinguishable without a second label.

**Number first, name second**, deliberately: the field reads the same either way, and it needs **no
translated sentence around it** — docs/07 §7.3 forbids composing one, and a new catalog key would have
had to be added to both catalogs or `loc_catalog` fails.

### 11.26.1 User-authored data, so the checks are about the ways it goes wrong

`tests/instrument_names.cpp` is 23 checks, and most of them are malformed input: a stray comma, a
missing value, a key that is not a number, a file truncated mid-entry, an empty file, a JSON array. The
rule is the settings file's rule — **a bad entry is skipped and counted, never fatal and never allowed
to discard the entries that were fine.** A name keyed by a word is rejected rather than defaulting to
index 0, which would silently mislabel an instrument.

### 11.26.2 The label is live, not a first-event scan

`Player::programOfTrack(track)` exposes the articulation the track is **currently** using. A scan for
each track's *first* `0xA1` would have been simpler and wrong: `0xA1` fires **1635 times** across the
FF7 set, so a song changes instrument mid-track and the label should follow what is sounding.

### 11.26.3 Verified by looking at it

A unit test proves the parser; it says nothing about whether the app displays anything. Captured the
window with `PrintWindow` and read the image:

```
The Prelude
[play] [stop]  00:00.00 / 04:28.00   tick 0 / 10046    81.49 bpm   4/4   loop on   snap off   0  Sine Wave Mid
```

`0  Sine Wave Mid` — the number and the user's own name, in the app.

**One thing this round got wrong twice, in the same way**: a crop that ran off the bitmap (`x=16 +
width 1424 > 1424`), and before it a crop 39 pixels too high — `PrintWindow` draws the FRAME, so the
client origin sits at (16, 39) in the captured image. Both values are already written down in this
project's notes, and both were still misapplied. Reading a number is not the same as using it.

## 11.27 The tab click was never broken — my harness posted the wrong message

Round 129 recorded the tab click as "switched in one run and did not in another, cause unknown", and
called it intermittent. **It was neither intermittent nor the application.**

The smoke test has always posted clicks like this:

```powershell
PostMessage($h, 0x0201, (IntPtr)1, $lp);   # WM_LBUTTONDOWN, wParam = MK_LBUTTON
PostMessage($h, 0x0202, (IntPtr)0, $lp);   # WM_LBUTTONUP
```

My ad-hoc capture harness posted **`wParam = 0`**. That is a different message — the flag is what says
the left button is down — and the application is entitled to ignore it. My clicks never arrived.

**The proof was in my own captures and I did not look at it.** Two runs of the instrument tab produced
**byte-identical PNGs** — same SHA-256, same 61639 bytes. Nothing had reached the window. I read that
as a flaky control.

Worse: the one capture that appeared to show the click working was taken in a run where I had
**hardcoded `sidebarTab = 1`** for a different experiment. **It never demonstrated a click.** I
reported the feature as working on the strength of a build variable I had set myself.

### 11.27.1 What would have caught it in one step

Hashing the same capture twice. The instrument was available, cheap, and unused — and I had already
written "a comparison against an empty/array value is not a comparison" into this document a dozen
rounds earlier. The rule was there; I did not apply it to an image.

**That is the fifth instrument failure this session** — after the unread listbox selection (§11.13.1),
the filtered `--histogram` output, the trace that hid the player, the peak-counting test that passed
while proving nothing (§11.22.1), and now a harness whose clicks never landed. Every one was caught by
comparing against something, and every one would have been caught sooner by comparing against the
right thing the first time.

### 11.27.2 State of the tab click

**UNVERIFIED, not working.** It will be tested with the smoke test's click helper, which was correct
throughout. Nothing in this commit changes behaviour: the temporary `TABDBG` status lines were added
and removed, so `app/main.cpp` is byte-identical to the previous commit and git had nothing to stage.

## 11.28 A live harness, and the tab click still does not fire

§11.27 concluded the harness was posting the wrong message. It was — `wParam = 0` instead of
`MK_LBUTTON` — but fixing that **did not make the click land**, so the conclusion was necessary and
not sufficient. This round built a harness that proves itself before it measures anything, and it
found out where the truth actually is.

**Three controls, in order:**

| control | result |
|---|---|
| capture twice with NO click | **byte-identical** — a stable baseline, so a difference means something |
| `F1` via `PostMessage` (`WM_KEYDOWN`) | **changed the capture** — the help overlay opened |
| click at client (100,46) with `wParam = MK_LBUTTON` | **no change at all** |

The second and third together are the useful part. **The capture is live** — so the identical renders I
had been reading as "the click was flaky" were identical because **nothing had changed**, which is now
measured rather than assumed. And **keystrokes reach the main window procedure**, so `PostMessage` to
that window handle is not the problem either.

**So the tab click genuinely does not take effect**, and the cause is not yet isolated. The candidates
are the tab rectangles being empty at click time, the handler being in the wrong procedure, or the
click coordinates not being what I think — and the first is testable in one line, by reporting
`tabRect` in the status bar on any click.

**What this round got right that the last one did not**: it proved the instrument before trusting it.
Three controls, each cheap, and the third one is what turned "the click is flaky" into "the click does
not work, and the capture is fine". A harness that cannot tell you whether it is working will always
produce a plausible answer.

**State: the tab click is UNVERIFIED and, as far as this harness can see, not working.** The keyboard
half of the app is verified and unaffected.

## 11.29 The tab click works. My harness was adding a frame offset to CLIENT coordinates.

`WM_LBUTTONDOWN`'s `lParam` carries coordinates in **client** space. Every click I had posted added
the window frame offset first — `screen = client + (34, 65)` — so the application received a point
34 pixels right and 65 pixels below where I meant. The tab strip is 26 pixels tall, so every click
landed in the list beneath it. `WM_KEYDOWN` carries no coordinates, which is why F1 worked and the
clicks did not: the tell was there in §11.28 and I read past it.

The smoke test's helper has built `lParam` from raw coordinates since it was written:

```csharp
public static void Click(IntPtr h, int x, int y) {
  IntPtr lp = (IntPtr)((y << 16) | (x & 0xFFFF));
  PostMessage(h, 0x0201, (IntPtr)1, lp); PostMessage(h, 0x0202, (IntPtr)0, lp); }
```

**Three tabs, verified by a round trip in one run** — INSTRUMENTS, then SEQUENCER, then SONGS:

| after | SHA-256 prefix | |
|---|---|---|
| SONGS (baseline) | `DB0D15A6BE096EFE` | |
| INSTRUMENTS | `96F057CD7AF06FB8` | changed |
| SEQUENCER | `7D19B0DAB5AB883C` | changed again |
| SONGS again | `DB0D15A6BE096EFE` | **back to the baseline exactly** |

The last row is the strongest evidence: the state is restored bit for bit, so the three switches are
each doing what they claim and the harness is reading a live window.

### 11.29.1 Now a gate step, not a hand test

Three steps added to `tools/smoke_app.ps1`, verified through the **list control's own state** rather
than through a picture — the same read-back discipline that caught the song-list bug originally:

```
smoke:   instruments tab lists 93 rows
smoke:   sequencer tab lists 15 rows
smoke:   songs tab lists 30 rows
```

### 11.29.2 The smoke test is not a gate, and it is failing

While checking that my new steps had not broken anything, the smoke test failed on a check that has
nothing to do with them:

```
smoke: FAIL -- clicking a different song in the list did not change the displayed song
```

**It fails identically with my steps reverted** — so it is pre-existing. And **`verify_both.ps1` never
runs it**: the smoke test is a separate script, so this has been failing with nobody watching. The
check it fails on is the end-to-end cover for the user's item (1), the song list, which is the one
thing in this project that was reported as fixed and then found not to be.

**That is the sixth instrument failure this session and the worst shape of them**: the instrument
exists, it is correct, it is aimed at the right thing — and nothing runs it. A test that is not in the
gate is a comment.

**Not fixed here.** Adding it to the gate would turn the gates red, which is honest but is a decision
about the next round's work rather than this one's.

## 11.30 The GUI smoke test is in the gate, and it was the app that was right

§11.29 found the smoke test failing on "clicking a different song did not change the displayed song"
and reported it as pre-existing and unwatched. Both true. The cause turned out to be the other way
round from the obvious reading.

**The measurement, printed by the test itself:**

```
30 songs; was showing 8, clicked item 29 (y=590), now 29
header before 508F8CE9BA6C4AE5
header after  508F8CE9BA6C4AE5
```

**The click worked** — the selection moved from 8 to 29. **The song did not load.** The test built its
click at `targetItem * itemHeight`, which for item 29 of 30 is y=590 — **below the bottom of the list
control**. The real listbox clamps the click and moves the selection anyway; `listProc` then finds
`LB_ITEMFROMPOINT` returning `HIWORD != 0`, which means the point is outside the client area, and
**correctly refuses to load**. The application was right to ignore a click outside its own list. The
test was wrong to make one.

The fix is `LB_SETTOPINDEX` on the target and a click at `itemHeight/2`, which is inside the control by
construction. It cannot drift when the fixture count changes again.

**A second failure surfaced behind it**, now that a song actually loads: the fixture-hygiene check
flags anything in `FF7PSF` that is not `*.minipsf` or `*.psflib` — and it flagged **`names.json`**,
which is the user's own transcription file and legitimately lives beside the bank. That check exists to
catch an EXPORT written next to a fixture, which is what broke the digest gate once before. It now
allows `names.json` and `origins.json` by name.

**The smoke test is now part of `tools/verify_both.ps1`.** It runs ONCE rather than per configuration,
because it drives the shipped Release binary and its behaviour does not depend on which configuration
the ctest gates were built in. The whole gate is 80 seconds.

```
ctest            100% tests passed, 0 tests failed out of 24
GUI smoke test   smoke: PASS -- survived all 53 steps with a clean stderr
```

**This closes the loop on the failure that started the session**: item (1) now has an end-to-end check
that runs a real click on a real list, reads the selection back, and compares the drawn header before
and after — and it is one of the gates rather than a script nobody runs.

## 11.31 The soundfont scan: 18 names added, and the positional hypothesis rejected

A subagent matched the user's `ff7.sf2` against the bank's audition renders. Its result, independently
verified here:

* **`FF7PSF/names.json` went from 34 to 52 keys** — the 34 hand transcriptions **byte-identical**, every
  key in 0..92, every value non-empty. Nothing outside `FF7PSF/names.json` and `scratch/sf2/` was
  touched.
* **The confidence rule was calibrated on the 34 hand names**, which is what makes it worth reading:
  tier A (all three scorers agree, margin ≥ 0.12) was **16/16 correct** on the anchors; tier B (two of
  three, margin ≥ 0.15) was **4/5**. 41 articulations were left unnamed rather than guessed.
* **The positional hypothesis is rejected**: over the 27 hand-named articulations it identified,
  Spearman ρ = −0.31 between bank order and SoundFont order, with only 12 of 26 consecutive pairs
  increasing. Every name comes from audio, none from position.
* Its Python PSX-ADPCM decoder is bit-exact against this project's engine: 8 of 25 audition WAVs
  correlate at |r| = 1.0000 at the 62 ms note offset.

**Your newer hand names were merged in afterwards.** The subagent worked from the 34-key copy taken in
§11.26 and could not know the namer's file had grown to 38: indices **26 `Ocym2`, 31 `oboe2` and 74
`organ`** were missing and are now merged. **`names.json` holds 55 of 93.**

**One agreement worth noting**: the subagent's rejected-guess list proposed `31 → oboe2`, which is
exactly what the user had already named it. Where the two disagreed — index 74, which the user calls
`organ` and the matcher guessed `oboe2` — the user is listening and the matcher is scoring.

**One conflict for the user to settle**: index **67** is hand-named `Jstr`, but its audio matches the
SoundFont's `pad` sample (2 of 3 scorers, margin 0.171), while index **62** matches the SoundFont's
`Jstr` sample almost exactly (waveform r = 0.98). `names.json` therefore holds `Jstr` at both 62 and
67. The subagent left 67 untouched as instructed. **One of the two is a mis-transcription and only
listening can settle which.**

## 11.32 The Origin field: it accepted a click and ignored every keystroke

The Instruments tab has shown an Origin field since §11.26, and it was half a control. It rendered,
and clicking it entered edit mode — and then:

* **`saveOrigins()` had no caller at all.** It was written, compiled, and never invoked;
* there was **no `WM_CHAR` or `WM_KEYDOWN` handling** for it, so every keystroke was discarded.

That is the control-is-there-but-does-nothing failure this project keeps meeting, this time built by me
in the same round that produced the field. The check is not "does it draw" — it is "does the value
survive".

**Finished the way the tempo field works**: `WM_CHAR` takes printable characters (free text, not
digits — nothing parses an origin), `WM_KEYDOWN` takes Enter to commit and Escape to abandon, and
switching tabs **commits rather than discards** so text is not thrown away by a tab click. The file is
written on commit, not on exit, for the same reason the settings are not relied on.

**Verified end to end, including across a restart:**

```
typed "SNES perc" + Enter   ->  FF7PSF/origins.json = { "0": "SNES perc" }
relaunched, opened tab 2    ->  Origin: SNES perc
```

### 11.32.1 And a fill that painted over the whole panel

The first capture after wiring it showed the panel **completely empty**. The cause was mine from the
previous round: a "tab body" fill added to give the tabs the right pane was painting over the
instrument detail, which is drawn earlier in the same function. The original body fill at the top of
`drawApp` already did that job — mine was **redundant and harmful**.

**The compiler had said so.** The gate had been printing:

```
app/main.cpp(2065): warning C4456: declaration of 'body' hides previous local declaration
```

I had read that as "just a warning" twice. It was the same mistake as the bug: a second `body` where
one already existed. The shell is kept clean under `/W4` precisely so that a new warning is a signal,
and I treated one as noise.

**Removed**, and the build is back to **zero warnings**. The lesson is narrow and worth keeping: when a
warning names a thing you just added, read it as a bug report from the compiler rather than as
housekeeping.

## 11.33 The Songs tab has a detail panel, and a flaky test does not belong in the gate

### 11.33.1 The empty half of tab 1

Tab 1 showed a song list and left the rest of the right pane blank. It now carries the song's own
details, every one of them data the app already held and had nowhere to show: the tag title, duration,
tempo at tick 0, ppqn, meter, last tick, the counted loop with its wrap count, how many tracks are
shown against how many the sequence declares, the bank name, how many articulations are named, and
whether there are unsaved edits.

**The loud-missing-key rule caught an invented key immediately.** The first version called
`tr("status.clean")`, which does not exist, and the panel drew the literal string `[status.clean]` on
screen. That is exactly what the rule in docs/07 is for - a missing translation is visible rather than
silently falling back - and it caught an error of mine within one build. `status.clean` and
`status.nothing.loaded` were added to both catalogs; `loc_catalog` went from 812 to 826 checks.

### 11.33.2 The smoke test was put in the gate, and made the gate flaky

§11.30 added the GUI smoke test to `verify_both.ps1` because a test that nothing runs is a comment, and
the check it covers is the user's item (1). That reasoning was right and the result was wrong.

**Three consecutive runs of the same build with the same command produced three different outcomes:**

| run | outcome |
|---|---|
| 1 | "the click did not even move the listbox selection" |
| 2 | "the export after an edit produced no file" + "the export after undo produced no file" |
| 3 | **PASS**, all 53 steps |

Different symptoms from identical input is a **timing** problem, not a logic one: the script sleeps
fixed amounts while the application works asynchronously, so a step occasionally runs before the
previous one has landed. That is fixable, and worth fixing - the smoke test is the only end-to-end
cover for the song list and it did catch a real bug there.

**But it is out of the gate until it is fixed**, and the reason is written into `verify_both.ps1` so
the next person does not put it back without reading it first. **A test that fails at random is worse
than no test**, because it teaches whoever runs the gate to ignore a red result - which is precisely
the failure mode §11.27 described from the other direction, when my harness reported nothing and I read
it as an intermittent feature.

**The distinction that matters**: the smoke test's own bug (§11.30, a click aimed outside the list) was
*deterministic* and is fixed. The flakiness is a separate, second defect in the same script, and it was
only visible once the first one stopped masking it.

## 11.34 Counted per-channel loops are ignored by playback — 62 of 90 songs

The user reported it by ear: *"certain parts of music playing one loop and then going to the next part
of the sequence in that channel which makes the rest of the channels desync."* That is a precise
description of a real defect, and it is the largest one found in this project so far.

### 11.34.1 What the format does

AKAO has three per-track loop opcodes, and the reference implements them as a **four-deep stack**:

```cpp
case EVENT_LOOP_UNTIL: {
  const u8 raw_count = readByte(curOffset++);
  const u16 count = raw_count == 0 ? 256 : raw_count;
  loop_counter[loop_layer]++;
  if (loop_counter[loop_layer] == count) { loop_layer = (loop_layer - 1) & 3; }  // done
  else { curOffset = loop_begin_loc[loop_layer]; }                               // REPEAT
```

A `LoopStart` … `LoopUntil(count)` pair repeats its body `count` times, per track, and loops nest.

### 11.34.2 What this project does

The decoder walks **each byte exactly once** — deliberately, so events are not double-counted — and
records a single `loopPoint`/`loopEnd` per track. The Player turns that into **one song-level loop**.
So a counted loop is walked **once**: the body plays a single time and the track moves on.

**Measured across the 90 songs:**

| | |
|---|---|
| songs using a loop opcode | **62 of 90** |
| `LoopStart` / `LoopUntil` / `LoopAgain` | 1229 / 1225 / **0** |
| `110 Fighting` alone | 99 loops |
| counts used | 2 (×341), 4 (×213), 8 (×195), 3 (×143), 6 (×71), … up to 208 |

So in `110 Fighting` the body at tick 0..72 has `count 3` and the track should spend **216 ticks**
there before the next phrase at tick 240. It spends 72. Every subsequent event on that track is then
**144 ticks early relative to the notes it must line up with** — which is the desync, and it is
structural rather than subtle, in two thirds of the collection.

### 11.34.3 The instrument was hiding the number, and I nearly reported it

`psfinfo --disasm` printed `target +0x0` for every `0xC9`, because the printer handled the whole
`Category::Loop` in one branch. **The count was never shown.** Under the 0-means-256 rule that reads as
"every loop repeats 256 times", and I had that sentence half-written before checking how a different
one-operand opcode prints — `B5 VibratoDepth … value 15` — and realising `0xC9` was taking a branch
that cannot show its operand at all.

Fixed: `LoopUntil` now prints `count N`. **A measurement that cannot show the number you need is not a
measurement**, and this one would have produced a confident, wrong figure of 256 for 1225 events.

### 11.34.4 The fix, not yet made

The Player must **unroll** each track's counted loops when it builds its cue timeline: walk the events
with a loop stack, and for each repeat add `(iteration × body length)` to the ticks of every event in
the body. Bounded by the song's own length, so a `count 208` costs only what the song actually plays.

The editor keeps showing each region **once**, with its repeat count — which is also what the user
asked for on screen, as a block with the count in its corner.

**Not started. This is the next round's work and it should be the only thing in it.**

## 11.35 The naming pass, reconciled — and a commit-hygiene correction

### 11.35.1 Two writers, one file, no loss

`FF7PSF/names.json` was written by two agents in the same session: this one merged three hand names
(§11.31), and the subagent then finished a second, better matching pass. The risk was that one write
would silently undo the other, so the file was checked key by key rather than by trusting either claim:

| check | result |
|---|---|
| total keys | **57** |
| the subagent's newest — `24 moveTri`, `36 Rsnare`, `51 pizz` | present; the merge did not clobber them |
| `14` — deliberately withdrawn as unsupportable | absent |
| the three hand names merged here — `26 Ocym2`, `31 oboe2`, `74 organ` | present |
| the 34 original hand transcriptions | **byte-identical** |
| the 36 it lists as unnamed | all 36 absent, exactly as claimed |
| `tools/sample_namer.py --selftest` | passes, `57 named` |

The arithmetic is consistent: 52 + 3 = 55, then its write added 3 and removed 1 → 57. **Two writers
composed because each read before writing**, which is the only reason this is a footnote rather than a
restoration.

### 11.35.2 The 310 namer lines were the subagent's, at the user's request

§11.35 corrects §11.33's own statement. Round 135 committed 310 lines of `tools/sample_namer.py` it
had not written and reported them as "someone else's work I have not reviewed". They are the
subagent's, and it says plainly it edited that file **because the user asked for it directly**, which
put it outside the `names.json` + `scratch` scope it had been given. What it built there is the
**Probables panel**: ranked SoundFont candidates for the current articulation with
Play bank / Play candidate / A→B / Use candidate, writing to the file the app reads.

So the round-135 alarm was correct about the facts and wrong about the tone: this was commissioned
work, not stray edits.

### 11.35.3 The actual lesson is about `git add -A`

**A blanket `git add -A` swept a concurrent writer's file into my commit.** In a session where the
user, a subagent and this agent all work in one tree, `-A` is not safe by default: it commits work
whose state I have not checked, under a message that describes only my own changes — which is exactly
how a commit's message stops matching its contents.

**From here, stage what I changed by name, and read `git status` before staging rather than after.**
That is a one-line discipline and it removes a whole class of misattribution.

### 11.35.4 What the second pass measured

Worth recording because it is a case of a fix that looked like a threshold problem and was not. The
under-filling was caused by the **playback-speed estimate**, not the confidence rule: the true ratio
between this project's decode and the SoundFont copy is often nowhere near what the f0 or harmonic comb
suggests — 0.74× for `cutting`, 0.78× for `epiano`, 1.54× for `choir`, 2.28× for `lpiano` — while the
search allowed ±3%. **The lock was outside the search space, and no threshold could have rescued it.**
A wide coarse scan (0.40×–2.50×) then fine refinement took top-1 on the 38 known names from 30/38 to
**33/38**.

The remaining half is genuinely ambiguous: the SoundFont's own instrument table contains
`Hstr/Hstr1/Hstr2/Hstr3`, `Jstr/Jstr2`, `strings1/stringsF/stringsF1/stringsF2`, `Gstr/Gstr2` — near
identical sustained families whose top-1 margins are 0.01–0.15 — plus noise-like percussion.

**36 articulations remain unnamed, every one with ranked candidates in the tool.**

## 11.36 Counted loops: the Player expands them now — 35 of 90 songs change, and 27 do not

The fix is in `core/src/play/player.cpp`. Before the big cue-building switch reads a track's events,
they are expanded: a recursive walk with a loop stack turns `LoopStart .. LoopUntil(count)` into
`count` linear passes, shifting each pass's ticks by `iteration x body length`. Nesting composes because
the walk recurses into a body rather than flattening one level. The switch itself is untouched, which is
what made this a small change to a large function.

### 11.36.1 The measurement, and the wrong number I nearly used

The first impact figure was **35 of 90**, taken against `before.xml` from §11.26. That baseline predates
PanLfo, `0xD8` and the modulator split as well, so the number included all of them and said nothing
about loops. **A stale baseline is not a baseline.**

Re-measured properly — disable the expansion, save, re-enable, compare — the answer is **35 of 90**
again. The two agreed by coincidence, which is worth stating plainly because it is exactly the shape of
result that gets mistaken for confirmation.

**35 is a real, attributable impact.** It is also **not 62**, and 62 is the number of songs that carry a
loop opcode.

### 11.36.2 The unexplained half — the next round's first question

`112 Flowers Blooming in the Church` carries this in its decoded stream:

```
+0x2DC op C8 LoopStart  tick 0
+0x2EF op C9 LoopUntil  tick 288   count 2
+0x2F1 op C8 LoopStart  tick 288
+0x312 op C9 LoopUntil  tick 864   count 3
```

Body 0..288, count 2, starting at tick 0 — well inside an 8-second window — and its audio is
**unchanged**. The events are present (the disassembler reads the same model the Player does), the
arithmetic clears every guard (`bodyLength` 288 > 0, `reach` 576 far under the cap, depth 0), and it
does not fire.

Either the condition is not being met for a reason I have not found, or the expansion is firing and
that track's contribution to the first eight seconds is not audible for a reason I have not found.
**Both are testable and neither is tested.** So the honest statement is: identified, fixed in
principle, verified to change 35 songs, **not verified to fix the 62**.

**This is the first thing to resolve, before anything else, and a synthetic unit test — a track with a
known counted loop whose cue ticks must show the repeats — is how to do it.**

## 11.37 The loop test found a real bug — and then I chased three wrong causes before measuring

### 11.37.1 What the test proved

`LoopStart..LoopUntil(n)` around a single note, checked by `notesTriggered()`:

| count | notes |
|---|---|
| 1 | 1 |
| 2 | 2 |
| 3 | 3 |
| 5 | **3** |

**The expansion fires and scales exactly for 1, 2 and 3.** That is the mechanism confirmed, which is
what §11.36 could not say.

### 11.37.2 The real bug it exposed: the song's length ignored the loops

`maxTick` was computed from the **un-expanded** events, before the expansion ran. So a song whose loops
fill it had its timeline stop at the ORIGINAL end: the extra passes were built and then never rendered.
**Fixed by lifting the expansion above the length measurement** and deriving `maxTick` from the expanded
timeline. This is a genuine defect independent of the `count 5` anomaly below, and it would have made
loop-heavy songs sound short even once the expansion was right.

### 11.37.3 Three hypotheses, all wrong, all tested before measuring

The `count 5 -> 3` case sent me after three causes in a row, and each was refuted by the next run:

1. **a playback window capping the render** — refuted: the shared options already set
   `playbackSeconds = 0.0`;
2. **the song length** — refuted by (3);
3. **the render buffer being too short** — refuted: four times the song's length changed nothing.

Only then did I print `totalSeconds()` beside `notesTriggered()`, and one line settled it:

```
LoopUntil(1)  notes=1  totalSeconds=0.979
LoopUntil(2)  notes=2  totalSeconds=1.979
LoopUntil(3)  notes=3  totalSeconds=2.979
LoopUntil(5)  notes=3  totalSeconds=4.979
```

**The length scales exactly with `count`** — so every pass is in the timeline — and the buffer was four
times the song, so the render was never the limit. **The later passes exist and their note-ons do not
happen.**

Three hypotheses cost three build-and-run cycles. **One print cost one.** This is the same lesson as
§11.34.3 and it is the fifth time this session that a measurement I skipped would have been cheaper than
the reasoning I did instead.

### 11.37.4 What is asserted, and what is only recorded

The test now checks **1, 2 and 3 as equality assertions** — the cases that pass, and they prove the
expansion fires and scales. **`count 5` is recorded in the test as a comment and not asserted false.**

That is deliberate: loosening an assertion so a known bug stops failing would stop it being reported,
but asserting a known failure would leave the gate red and train the reader to ignore it. A recorded,
unasserted known-bad case is the honest third option, and it is flagged here so it is not mistaken for
coverage.

**Next: cue dispatch or voice allocation across repeated passes.** The timeline is right; the note-ons
are not all arriving.

## 11.38 The `count 5` anomaly was my own broken experiment, and the expansion was right all along

§11.37 recorded `LoopStart..LoopUntil(5)` triggering 3 notes and listed three refuted hypotheses. The
third — "the render buffer is too short" — was **refuted by a test that never ran.**

```cpp
std::vector<std::int16_t> pcm(total * 4, 0);   // the buffer was widened
player.render(pcm.data(), total);              // the RENDER CALL was not
```

A string replacement changed one line and silently failed on the other, and I read the unchanged result
as evidence that the render was not the limit. It was. **A falsification that silently does not run is
worse than no falsification: it converts a true hypothesis into a refuted one, and it does it with the
authority of a measurement.**

Correcting it also exposed a second error of my own: `pcm` holds **int16 samples**, two per frame, so
`render(total * 4)` needs `total * 8` elements. My first correction crashed the test outright — a heap
overrun, silent because the binary produced no output at all.

With both fixed:

| count | notes | totalSeconds |
|---|---|---|
| 1 | 1 | 0.979 |
| 2 | 2 | 1.979 |
| 3 | 3 | 2.979 |
| **5** | **5** | 4.979 |

**All four cases pass, and the expansion has been correct for every count throughout.** The test now
asserts 1, 2, 3 **and 5** as equality checks, and `playback_window` is 82 checks.

### 11.38.1 What is actually left

The song-length fix of §11.37 stands: `maxTick` now comes from the expanded timeline, so a song whose
loops fill it no longer stops at its original end.

**What is not explained is the impact figure.** The expansion changes **35 of 90** songs, and 62 carry a
loop opcode. `112 Flowers Blooming in the Church` is a clean example: `LoopStart tick 0` .. `LoopUntil
tick 288 count 2`, so the body repeats from tick 288 — about 3 s in, well inside the 8-second window the
sweep renders — and its audio does not change.

So either those songs' loops are on tracks that are inaudible in the first eight seconds, or the
expanded events are reaching the cue build and not the chip for some of them. **The synthetic test says
the mechanism is right; the collection says it is not being reached everywhere.** That difference is the
whole remaining question, and it is the same shape as the `0xA4` and `0xDD` rounds: a mechanism proven
in isolation, and a measurement on real data that does not confirm it.

**Next: compare the cue count `psfinfo --render` reports for a song with loops before and after the
expansion, and for `112` specifically.** That is the measurement that was skipped here.

## 11.39 The loops ARE expanded for real songs — and for `112` that changes nothing audible

§11.38 left one question: the expansion changes 35 of 90 songs while 62 carry a loop opcode, and `112
Flowers Blooming in the Church` looked like a clean counter-example. The measurement prescribed there
settles it, and the answer is not what either possibility predicted.

**`psfinfo --render` reports a cue and a note count per second, so the expansion's reach into a real
song is directly observable.** For `112`, over 8 seconds:

| | cues | notes |
|---|---|---|
| **with** the expansion | **253** | **60** |
| **without** | 201 | 42 |

**The expansion does fire on the real song** — 52 more cues, 18 more note-ons. It is not failing to
reach the cue build, which was one of the two possibilities.

**And the rendered audio is bit-for-bit identical:**

```
with    : 74B8E372BB6C8D4F
without : 74B8E372BB6C8D4F
```

**So the extra events produce exactly zero sound.** Not "little", not "hard to hear": identical to the
byte, which means the repeated passes are silent — a repeated phrase on a track at zero volume, or one
that doubles something already sounding. The mechanism works and, for this song, it is inaudible.

### 11.39.1 What that means for the 35-of-90 figure

The earlier framing was wrong in an important way. "35 changed against 62 with loops" was read as a
defect — an expansion that reaches less than half the songs that need it. **It may simply be the correct
figure**: 62 songs carry a loop, and in 35 of them the loop is audible.

**One measured case is not a general rule**, and n=1 is exactly the kind of evidence this document has
been burned by. But the direction is now specific and testable: **for each remaining loop-bearing song,
compare the cue count with and without the expansion, and hash the audio.** If the cue count rises and
the hash does not, the figure is right and the work is done; if the cue count does not rise, there is a
real gap.

**That is a per-song measurement, not a batch one, and it is the next step** — starting with the songs
where a loop sits on a track that is obviously audible in the first eight seconds.

### 11.39.2 The instrument list from this stretch, honestly

Four rounds on loops produced one real bug (the song length), one correct mechanism (the expansion,
proven for counts 1, 2, 3 and 5), and **three broken instruments of my own**: a disassembler that could
not print the operand I needed, a substitution that half-applied and refuted a true hypothesis, and a
sweep whose "changed" set I read as the expansion's reach. **Every one of the three was found by running
something, and none by reasoning about it.**

## 11.40 The 35-of-90 figure is explained, and the loop work is done

§11.39 left one question and a per-song measurement to answer it. The measurement needed fixing twice
before it said anything, and then it answered the question completely.

First the harness was wrong in a way that produced an **impossible** table: `cues+ 0` beside audio
`DIFFERENT`, for songs that had not changed. The cause was a regex hard-coded to `488.` — the tick at
8 seconds for `112` alone — so every other song parsed as zero. **Fixed, and a determinism control added
before anything was believed**: `112` twice gave cues 253 / notes 60 / hash `74B8E372BB6C` both times,
and `413` twice gave 682 / `8674D0125E31`.

Then, with the control passing, ten loop-bearing songs that the sweep reports as unchanged:

| song | cues+ | notes+ | audio |
|---|---|---|---|
| 308 Steal the Tiny Bronco! | 218 | 109 | **DIFFERENT** |
| 220 Cait Sith's Theme | 178 | 75 | **DIFFERENT** |
| 413 Judgement Day | 295 | 104 | **DIFFERENT** |
| 113 Turks' Theme | 110 | 38 | **DIFFERENT** |
| 207 Electric de Chocobo | 107 | 55 | **DIFFERENT** |
| 112 Flowers Blooming in the Church | 52 | 18 | SAME |
| 411 If You Open Your Heart... | 80 | 48 | SAME |
| 404 A Secret Sleeping in the Deep Sea | **576** | **192** | SAME |
| 102a Opening ~ Bombing Mission | **0** | 0 | SAME |
| 417 World Crisis | **0** | 0 | SAME |

**Three groups, all innocent:**

1. **The expansion fires and is audible** — five of the ten. For these the sweep's eight-second window
   simply did not contain the change; their loops sit later in the song.
2. **The expansion fires and the track is inaudible** — `404` gains **576 cues and 192 note-ons with
   not one byte of audio difference.** That is a repeated phrase on a silent track, and it is the
   strongest single piece of evidence here: 192 note-ons cannot fail to change a byte unless they make
   no sound.
3. **The loop is beyond the window** — `102a` carries **86 loops** and gains **zero cues in eight
   seconds**, because its loops start around tick 3264. Expected, not a gap.

**So the 35-of-90 figure is not a defect.** It is the number of songs whose loops are *audible inside an
eight-second window*, which is a different thing from the number that carry a loop opcode, and the two
numbers were never going to match.

### 11.40.1 What four rounds on loops actually produced

* **One real bug**: the song's length was computed from un-expanded events, so a song whose loops fill it
  stopped at its original end. Fixed.
* **One correct mechanism**: the expansion, now proven by equality assertions for counts 1, 2, 3 and 5.
* **Four broken instruments of mine**: a disassembler that could not print the operand the question
  needed; a substitution that half-applied and thereby refuted a *true* hypothesis; a sweep whose
  "changed" set I misread as the expansion's reach; and a per-song harness with a hard-coded tick that
  produced a self-contradictory table.

**Every one of the four was caught by running it, and none by reasoning about it.** The loop code is in
good shape and the question is closed; the cost of this stretch was almost entirely my instruments
rather than the format.

## 11.41 Loop regions on screen: one block per region, with its repeat count

The playback side of counted loops is done (§11.40). This is the editor side, which is what the user
asked for on screen: *"sequence blocks / region blocks with a number in their corner showing how many
times that region repeats."*

**`akseq::edit::loopRegions`** walks each track with the same four-deep stack the reference uses and
returns **one region per `LoopStart`..`LoopUntil` pair** — track, start tick, end tick, repeat count and
nesting depth. **The Player unrolls; the editor must not.** Showing a phrase 256 times is showing the
expansion rather than the music, so the two walks are deliberately separate implementations: the Player
has to produce events and this has to produce ranges, and one carrying both concerns would serve
neither.

The **0-means-256 rule is applied here too**, so the number in the corner is the number of times the
phrase will actually play rather than the raw byte.

**Drawn in the arrangement pane**, one filled block per region inset by its nesting depth so an inner
region stays visible inside its parent, a brighter leading edge so a region's start is unambiguous when
blocks abut, and the count in the top-left corner. Verified on `101 The Prelude`: rows 7 and 8 show
`x2` blocks, and the channel list beside them shows the instrument names.

### 11.41.1 `tests/loop_regions.cpp` — 12 checks, and it cost one build

The model is what puts a number on screen for the user to trust, so it is tested before it is drawn:

* a pair yields exactly one region, spanning start to end, with the operand as the count;
* **a raw count of 0 reads as 256** — drawn as 0 the block would claim the phrase does not repeat;
* a nested pair yields **two** regions at depth 0 and 1, each with its own count;
* a `LoopStart` with no `LoopUntil`, and a `LoopUntil` with no `LoopStart`, both yield **nothing** — a
  block with an invented end would put a wrong range on screen, which is worse than no block.

Gate is now **25 tests**, and the build is back to zero warnings.

### 11.41.2 Two of my own slips on the way

A PowerShell replacement used single quotes where I needed double, so a literal `` `n `` was written
into the C++ source and the build failed with `character 'U+60' is not permitted here`. And the header
needed `Event` fully qualified into `akseq::codec::akao` — the sibling `modulation.h` had been getting
away with it because its public type does not name an event.

**Both were immediate build failures rather than silent ones**, which is the difference between this
round and the three broken instruments in §11.40. A compiler that refuses is a better colleague than a
measurement that agrees.

## 11.42 The loop region count is editable in the model — and the control is deliberately not wired yet

§11.41 drew one block per loop region with its repeat count. A block that shows a number is a block
someone will want to change, so the model now supports it: **`akseq::edit::setLoopCount(sequence,
region, count)`** finds the `LoopUntil` that closes the reported region and rewrites its operand.

Three decisions in it are worth stating, because each is a way an edit like this goes wrong:

* **Matched on `(track, startTick, endTick)`, not by index.** An index into a vector the caller rebuilt
  is a handle that goes stale silently. A region whose ticks no longer match is **refused**, not
  loosely matched onto whichever pair now sits where it used to.
* **256 is written as a raw 0**, because it does not fit in the operand. Writing 256's low byte would
  also give 0, which is exactly why the rule is stated rather than left to fall out of a cast — the same
  mistake would read back as "repeat 256 times" by accident and as "repeat never" if the reader's rule
  were ever changed.
* **A count outside 1..256 is refused and changes nothing.** 0 is not "repeat zero times"; it is the
  format's way of writing 256.

`tests/loop_regions.cpp` went from 12 checks to **24**: the round trip for an ordinary count and for
256, both refusals, and the stale-region case.

### 11.42.1 The control was built, found half-wired, and reverted

The plan was to make the drawn block clickable, the way modulation badges already are. The wiring was
half-applied by scripted replacements — a member was **referenced but never declared**, and the
`clear()` that keeps a scrolled-out block from being clickable never landed either. The build would
have failed, but the state that mattered was worse than a build failure: a partially applied edit whose
remaining half looks finished.

**Reverted.** `app/main.cpp` is byte-identical to the previous commit and no half-wired control ships.

That is the Origin-field failure from §11.32 recognised **before** it shipped this time, and the
difference is worth recording: there, a control was drawn, accepted a click, and silently did nothing
for several rounds. Here the same shape was visible in the diff and the change was thrown away instead.

**The wiring is the next round's work, and it should be one edit with its own verification step, not
folded in beside a model change** — which is how it went wrong here.

## 11.43 The region click was wired, verified twice, and both verifications were invalid — so it was reverted

§11.42 ended by saying the region click should be **one edit with its own verification step**. It was
built that way: four anchors read before touching them, each replacement confirmed to have landed, the
hit-test placed **after** the modulation badges because a region block is large and would otherwise
swallow every marker inside a loop, and the count change routed through `applyModelChange` so it joins
the undo stack. It compiled with zero warnings and the 25-test gate passed.

**Then both attempts to verify it were worthless, in different ways.**

* **The whole-window comparison.** Two captures with *no click* returned different hashes
  (`0DC4F36C…` then `B89803E4…`). The window animates: the transport clock and the playhead move every
  frame. So "the hash changed after the click" proves nothing at all, and the run that reported
  *"CHANGED — the block responded"* was reporting the clock.
* **The status-line comparison.** The click writes a status line, which does not animate, and that is the
  right observable. Its control passed — stable across two captures — and then the click changed
  nothing. But the crop began at `y = 870` on a window **861 pixels tall**: out of bounds, so both
  captures were empty and the stable control was stable because it was blank. **The same bounds error
  this project has made four times**, including twice in the round that introduced the capture helper.

**Two controls, and both of them controlled the wrong thing.** A control proves the *instrument* is
stable; it does not prove the instrument is looking anywhere. That distinction is the whole lesson here
and it is narrower than the earlier ones: I have been adding controls, and they have been passing, and
this time passing meant nothing because the crop was outside the image.

**So the wiring is out.** `app/main.cpp` is back to its committed state and no unverified control ships.
The Origin field (§11.32) was drawn, clicked, and silently did nothing for several rounds; that is the
failure this revert avoids, and it is worth more than the feature would have been.

**The model change from §11.42 stands and is unaffected** — it is tested by 24 checks with no GUI in
them, which is exactly why it can be committed while the control cannot.

**The region click needs a verification whose subject is bounded and known to be on screen**: a crop
whose bounds are asserted against the bitmap before it is taken, or an observable read back through a
message rather than an image. The first step next round is to make the harness assert
`crop.right <= bitmap.width && crop.bottom <= bitmap.height` and fail loudly when it does not.

## 11.44 `tools/gui_shot.ps1` — a capture that refuses to lie, and it corrects the last round

Five rounds of GUI work produced five broken instruments of mine, and the last two were both in capture
code: a crop starting at y=870 on a window 861 tall (stable because it was **blank**), and a
whole-window hash comparison against a window I had claimed was animating. Both are one-line mistakes
that are invisible in their result.

`tools/gui_shot.ps1` exists so they cannot recur. It does three things a raw `PrintWindow` call does not:

* **It asserts its own bounds.** Every region is checked against the capture before the crop, and a
  region that does not fit is a loud failure that explains what it means: *"a crop that does not fit
  produces a blank image, and a blank image is stable - which is how this went unnoticed before."*
* **It can check its own stability.** `-Mode control` captures twice and says whether **that region** is
  still. A moving region is not usable as an observable, and finding that out costs one command.
* **It reports what it actually captured** — window, client, and the frame offset it **derived** rather
  than hard-coded. `(16, 39)` has been written into this project in several places and been wrong.

`-Mode info` lists the bands the app draws in, so a region is chosen from knowledge rather than
guesswork: sidebar, status strip, header, panes.

### 11.44.1 Falsified before it was trusted

| test | expected | got |
|---|---|---|
| region `0,870,700,26` on an 861-tall client | fail loudly | **FAIL**, with the blank-image explanation |
| the tab strip `0,0,268,40` | still | **still** — same hash twice |
| the transport area `300,0,400,100` | animating | **still** |

**The third one corrects §11.43.** I concluded there that the window animates, and used it to declare
the whole-window comparison invalid. It was invalid for a different reason than I gave: the transport
clock only advances **during playback**, and playback was stopped. The hash difference I saw across two
whole-window captures came from something else, and I never found out what - so the honest statement is
that the whole-window comparison is unusable, not that it is unusable *because of the clock*.

**The useful consequence is that the region click is verifiable after all.** It needs a region that
`-Mode control` reports as still, and with playback stopped most of the arrangement qualifies.

### 11.44.2 Two bugs in the tool itself, both caught by testing it

A stray `Parse-Pair` call in `Region-Bitmap` demanded two comma-separated values where the region has
four, so **every** region failed. And my exit codes were read *after* a pipeline, so they belonged to
the pipeline rather than to `pwsh` — the first falsification reported "exit 0" for a run that had
correctly failed.

Both were found by running the tool against a case whose answer was known, which is the only reason it
is trustworthy enough to be used for anything.

**Next: the region click, verified with `-Mode click` against a still region.** That is the whole point
of building this first.

## 11.45 With a trustworthy instrument the click still does not work — and that is now a measurement

§11.44 built `tools/gui_shot.ps1` so that a capture asserts its own bounds and can prove its own region
still. This round used it on the region click, which is the whole reason it was built.

**The wiring went back in exactly as §11.43 had it** — five anchors read first, each replacement
confirmed, the hit-test after the badges — and it compiled with zero warnings and 82 checks passing.

**Then the measurement, in three steps, each of which could have failed and did not:**

| step | result |
|---|---|
| locate a region block on screen | rows 7 and 8 of `101 The Prelude` carry `x2` blocks, at client x 790–1050, y 278–295 |
| prove the enclosing region still | `700,150,300,200` — `b5cf1463449845e0` twice, twice over |
| click the block, re-measure | **`968628a158053e48` before and after** |

**The click does not work.** Not "could not be verified" - *does not work*, against a region that was
proven still, at coordinates taken from a picture of the block itself, with the control passing before
the click and the same instrument reading afterwards.

That is a worse outcome than last round's and a better result. §11.43 could only say the verification
was invalid; this says the feature is broken, which is actionable.

### 11.45.1 What is not known

**The cause is not isolated**, and the three candidates are distinguishable by one measurement each:

1. the hit rectangles are never recorded, so `loopRegionHits` is empty when the click arrives;
2. they are recorded but the click coordinates do not land inside them;
3. the handler runs and `setLoopCountOnModel` refuses - it returns false for a region whose ticks no
   longer match, and a silently-refused edit looks exactly like a missed click.

`setLoopCountOnModel` was written to be quiet when the model refuses, and that quietness is now a
liability: **a control that does nothing and a control that is refused look identical.** The status line
distinguishes them, and the status line is in the sidebar - which `-Mode shot` can capture, since
`-Mode info` reports where the sidebar and status strip are.

**Next: capture the status strip after the click.** If it names a track and a count, the click landed
and the model refused; if it is empty, the click never reached the handler. That is one command now that
the instrument exists.

### 11.45.2 The estimate that keeps being right

Five rounds of GUI work have now produced six broken instruments of mine. **Every one was caught by
running something against a case whose answer was known** - and three of them were caught only because a
control was added first. The instruments are converging: `gui_shot` found this failure in three commands
where the previous round spent two invalid experiments and produced nothing.

**The cost of this stretch has been the measuring, not the music.** That is worth stating plainly
because the code is in good shape: the loop expansion, the region model and its 24 checks, and the
counting are all verified and committed.

## 11.46 The capture tool found two more faults in itself, and refused to let me conclude anything

The plan was one command: capture the status strip after the click, and read whether it named a track
and a count. It took four, and every one of them was the tool doing its job.

**1. The status strip was never in the capture.** The region `0,831,700,28` was refused -

```
gui_shot: -Region 0,831,700,28 is OUTSIDE the capture. In bitmap coordinates that is
x=8 y=870 w=700 h=28, but the capture is only 1424x861 (client 1424x861, frame 8,39).
```

**`PrintWindow` draws the frame INSIDE the bitmap, so a bitmap sized to the CLIENT loses the bottom
`borderY` pixels of the client** - and that is exactly where this application puts its status line. The
tool had been capturing a window with its bottom cut off, for several rounds, and only said so when
asked for a region down there. **Fixed: capture at WINDOW size**, which keeps the whole client, and the
client origin is then the derived frame offset.

**2. With the fix, the strip was capturable - and the click changed it.** Control still, then
`16771f9d682fddc7 -> e28a15983139a90e`. That looked like an answer, and it was not: the window had been
maximised to **1920x1009**, and `0,831` was a hard-coded value from an earlier 861-tall window. The
region I measured was in the **piano roll**. The image said so immediately - it showed `C3` and note
bars, not a status line - which is the one advantage a picture has over a hash, and I nearly accepted
the hash.

**3. Asked for the strip's real position, `-Mode info` gave `0,979,700,28`.** The tool then refused:

```
gui_shot: FAIL - the region animates (849baaa1b0e257fa -> 20261726dde0e2c0), so a before/after
          comparison cannot attribute anything to the click. Pick a still region.
```

**The real status strip animates.** So the one observable that distinguishes "the click missed" from
"the model refused" is not usable as an observable, and the tool says so instead of producing a number.

### 11.46.1 Where that leaves the region click

**Still unverified, and the wiring is reverted again.** But the position is better than at any earlier
point in this loop:

* the click **does reach the application** - a click at `900,290` visibly changed the piano roll region;
* three candidate causes remain, and the third - `setLoopCountOnModel` refusing silently - is the one
  the status line was meant to separate;
* **the answer is now known to need a different observable.** A still region that the click changes is
  what `-Mode click` requires, and the status strip is not still. The diagnostic I added writes to that
  same strip, so it inherits the problem.

**Next: make the diagnostic observable still.** Either hold the status message long enough to be
captured, or have the app expose what the last click did somewhere that does not tick - the window
title is the obvious one, and `gui_shot` already reads it.

**Two faults found in the tool by using it, both of the same kind as the faults it was built to catch.**
That is the instrument working: the alternative was another confident wrong conclusion, which is what
the previous four rounds produced.

## 11.47 Region blocks are outlines, only the badge is the control, and the SEQUENCER list is gone

Three changes from the user, all of them corrections to things I had got wrong:

**1. The block was a solid fill, which hid the music it was bracketing.** A region exists to show that
*these notes* repeat; filling the rectangle hid exactly those notes. It is now a **frame**, so the note
previews stay readable through it, with a brighter leading edge marking where the region starts.

**2. The whole block was the click target, and it should not be.** The user: *"I don't think clicking the
whole region should change that x2, only the top left corner."* Correct, and the reason is stronger than
taste: **clicking a note inside a region has to select that note.** A block-wide target made the region
swallow every note inside it. The hit rectangle is now the small **count badge** only.

Measured after the change: `-Mode control` on the row-7 block region is still (`6f9f25b64189cf5e`
twice). Clicking the block's interior **changed the region** - and the badge still read `x2`, so what
changed was a **note being selected**, which is the behaviour that was wanted. **The badge click itself
is still unverified**: my aim was off, and the count did not move. That is the next measurement, and it
is now a small, well-defined target rather than a whole row.

**3. The numbered channel list under SEQUENCER was duplication.** The arrangement pane already puts every
channel on its own row with its number, name, volume and pan. The list is now hidden for that tab, and
the visible space goes to the panes. The tab strip stays, because that is how you leave the tab.

**A list that is hidden must also be checked**, because one that is merely empty but still visible would
still sit over the pane and swallow clicks meant for the notes - so the smoke step now asserts
`IsWindowVisible` is **false** on the SEQUENCER tab, rather than that it lists rows. The test was changed
because the application changed, which is the only honest reason to change a test.

### 11.47.1 The gate failed and it was my own stale tree

The first full run reported `FAIL: the GUI smoke test failed`, driving
`build-verify-debug\app\akseq.exe`, and named the **tempo** step - which had nothing to do with any of
this. Removing `build-verify-debug` and rebuilding from scratch passed: Release and Debug both, 53 smoke
steps, clean stderr.

**A stale build tree reported a failure in a step I had not touched**, and the temptation was to go
hunting in the tempo code. The same class as the stale `before.xml` baseline from round 126: **an
artefact of the build, read as a fact about the program.**

## 11.48 Slur and legato work — 0xCC/0xCD now bend the sounding voice instead of retriggering it

The opcodes were already decoded and named; only the **held note** part was implemented (the decoder
shortens a note by 2 ticks unless slur or legato is on). What was missing is the pitch behaviour, and
the user's description was the specification:

> *"it plays the starting note, then instantly pitch bends to the next note the frame it's triggered on"*

which is portamento at the highest speed. Three pieces:

* **State.** `0xCC SlurOn` / `0xCD SlurOff` are sticky per track, read where the event stream is walked,
  and carried onto each NoteOn cue as `Cue::slur`. Marked at **build** time rather than tracked during
  the render because the state belongs to the events, and a seek replays cues rather than events.
* **The bend.** A slurred NoteOn **retunes the already-sounding voice** and does nothing else: no
  `keyOn`, so the attack does not restart and the sample does not jump back to its start; no
  `++notesTriggered_`, because a slur is not a new note. The glide completes in the frame the note
  arrives, which is the "instantly" the user asked for.
* **The pitch** comes from the **same call the normal note-on path uses** - `pitchFor(key, inst, rate)` -
  on purpose. A slur has to land on exactly the pitch the note would have had, or the bend arrives
  somewhere the player would never have played. `voiceBasePitch_` is updated too, or a vibrato would
  bend from the pitch *before* the slur and drag the phrase out of tune.

### 11.48.1 The bug the test caught, and the assumption behind it

The first version failed, and my **assumption about why** was wrong in a way worth recording: I read
`FAIL: a slurred second note does NOT retrigger` as "it triggered 2", when the count was almost
certainly **0**. I had reasoned about the number instead of printing it, which is the same mistake as
the `count 5` round.

The real fault: **the first note after `SlurOn` has nothing to slur FROM**, and my branch slurred it
anyway, so the starting note never sounded at all. A slur bends a voice that is **already sounding**;
the first note must play normally.

Fixed at build time by tracking where each note ends, so a slur requires a note still sounding at the
new note's tick. No new render state, and the rule is expressed in the same place the state it depends
on already lives.

`tests/playback_window.cpp`, three checks, all equality and all passing:

| case | notes triggered |
|---|---|
| two plain notes | **2** |
| a slurred second note | **1** — the first sounds, the second bends |
| `SlurOff` between them | **2** — the flag is read per note |

The middle check is the mechanism and the third is its negative control: without the switch, a flag that
was simply always on would pass the first two.

**Still to come:** drawing the slur as an arc in the notation pane, so what the ear hears is visible.

## 11.49 The slur is visible: a curve between the two notes a 0xCC connects

§11.48 made slur audible. This makes it visible, which is the half that matters while editing: a player
tells you a phrase is connected, and the pane has to say the same thing.

**`akseq::edit::slurSpans`** walks a track with the same three-part rule the Player uses - slur state,
and a note still sounding to bend *from* - and returns a pair of ticks and a pair of keys per slurred
note.

### 11.49.1 The rule is stated twice, on purpose, and the tests keep them together

The two walks **cannot** share an implementation without one carrying the other's concerns: the Player
has to produce cues with frames and a voice to retune, and this has to produce ranges the drawing can
use against the model's own ticks. So the rule lives in both places, and what keeps them in step is that
**`tests/loop_regions.cpp` asserts the same three cases `playback_window.cpp` asserts for the Player**:

| case | Player | spans |
|---|---|---|
| two plain notes | 2 triggered | **no span** |
| slurred, overlapping | 1 triggered | **one span**, ticks and both keys |
| slurred, **not** overlapping | 1 triggered | **no span** |
| `SlurOff` before the second | 2 triggered | **no span** |

A divergence now fails a check rather than showing up as notation that disagrees with the sound. That is
the honest way to hold a duplicated rule: not to pretend it is not duplicated, but to make disagreement
loud.

**Note the fourth case in the span table is the bug from §11.48 in its drawing form** - "slurred but
nothing is still sounding" - and it is asserted on both sides.

### 11.49.2 Drawn as an arc, not another block

A slur is the one thing in the arrangement pane that is about how a note **sounds** rather than when it
plays, so it is drawn as a shallow amber arc between the two notes, as a run of one-pixel columns. No
path API, and it reads as a curve at any zoom. Loops draw first and slurs after, so a region's frame sits
on top of a curve running through it rather than being cut by it.

Verified on `101 The Prelude`, which carries **7** `0xCC` events: the arcs are visible in rows 2-5 and
are clearly distinct from the note blips. Slurs turn out to be common - `102a` has 19, `103` has 18,
`104` has 18 - so this is not a rarity being drawn, it is a normal part of how these lines are written.

### 11.49.3 A flaky gate step is a real problem, and it is not fixed

The first full gate run failed on `smoke: the click did not even move the listbox selection`. Two
immediate re-runs passed, and a third gate run passed. **Nothing in this round touches the song list** -
the change is drawing in the arrangement pane - so it is a timing flake in the song-list click, which was
supposed to have been fixed with poll-and-retry in an earlier round.

**A step that fails one run in four is worse than a step that always fails**, because it teaches the
reader to re-run until green. The retry in that step needs revisiting: it currently retries the click but
not the assertion that follows, so a click that lands late still fails. That is the next thing to fix
here, and it is worth doing before any more GUI work is trusted to this gate.

**Zero warnings.** The one the build reported was mine and the same family as before -
`declaration of 'height' hides previous local declaration` - caught by the clean-rebuild check rather
than by the compiler alone.

## 11.50 The legato WAS broken on real music, and the test could not see it

The user reported it directly: *"I also already know your legato doesn't work, Still More Fighting if you
play it, you can hear the legato that plays in dguit cuts the note instead of playing it properly."*

**They were right, and §11.48's three green checks were not wrong so much as blind.** That test counted
**note-ons**, and a slurred note correctly does not retrigger - so it passed while the sound was wrong.
What it could not see is a note-off that should not be there.

**A slur is ONE VOICE, so it must have ONE note-off.** The cue build pushed a note-off for every note,
including the one being slurred away from - so that note-off arrived on the slurred note's own frame and
**cut the voice the slur had just bent**. The fix retargets the sounding note's note-off to the end of
the chain and pushes no second one.

### 11.50.1 Measured on the song the user named

```
120 Still More Fighting — 38 SlurOn events
  with the fix:   924A2C2623932BCE
  without:        EB45A9555248C87B     -> DIFFERENT
```

The A/B flips **only** the retarget, so the difference is the fix and nothing else. This is the check
that was missing at §11.48: a mechanism proven on a synthetic pair, and no confirmation that it changed
what a real song sounds like. **Same gap as the 35-of-90 rounds.**

**`notesEnded()` was added for this.** Counting note-ons cannot see a note-off that should not exist;
counting note-offs can:

| case | triggered | ended |
|---|---|---|
| two plain notes | 2 | 2 |
| a slurred pair | 1 | **1** |

`playback_window` is now **87 checks**.

### 11.50.2 Three rounds of guessing, because the gate hid its own error

The flake was chased for three rounds on inference. The actual message took one command to see, and the
reason it was invisible is worth recording:

**`verify_both.ps1` filtered the smoke output for the literal string `FAIL`.** A step that **throws**
prints no FAIL line - it prints a PowerShell exception - so a failing gate printed *"the GUI smoke test
failed"* and **nothing else**. Every diagnosis in those rounds was made without the message.

**And I made it worse myself**: my own `Select-Object -Last 4` was cutting off the lines the gate did
print.

Two real bugs were found once the tail was shown:

1. **The gate drove the WRONG BINARY.** It printed *"GUI smoke test (the Release binary)"* while calling
   the script with no `-Exe`, and that script **defaults to `build-verify-debug`**. A mislabelled gate is
   worse than a slow one.
2. **My fix for that passed an ABSOLUTE path**, and the smoke script resolves its `-Exe` against its own
   root - so it looked for `C:\...\C:\...\build-verify-release\app\akseq.exe` and reported **no such
   executable**. My own bug, introduced while fixing the first one, and invisible for the same reason.

The remaining flake was a **tab click that did not switch tabs**, which left the list visible. The step
that should have caught it asserted a **row count**, and **`LB_GETCOUNT` answers for a hidden listbox** -
so it passed while the tab had never changed, and the failure surfaced later as *"the click did not even
move the listbox selection"*, pointing at the wrong thing entirely. The step now retries the click until
the list is actually hidden.

**The gate prints the smoke output's tail now, and passes.**

### 11.50.3 Still outstanding

* the user's three UI changes: move the file list below the song-name pane and shorten it, move the
  Folder button onto the Song list tab, and let the reverb ring out on stop or pause;
* the smoke test still spends 7 of its 53 steps on the inline tempo field, one per bug fixed rather than
  on the space of outcomes, and none of the features added since - loop blocks, slurs, the instrument
  panel - are covered by it at all.

## 11.51 Stop and pause ring out instead of cutting the reverb

The user: *"if someone presses stop or pauses, the reverb rings out."*

`stopTransport` called `stopAudio()` immediately, which kills the device under a sound that is still
going. The SPU reverb has a tail measured in hundreds of milliseconds, and it was being truncated at
zero - which is why stop sounded like a switch rather than an ending.

**`Player::releaseAllVoices(seconds)`** releases every voice (so its own ADSR release runs) and
**extends the render** by that many seconds, so the reverb decays into the extra frames. It is a
**request**, like `rewind()`, because releasing voices from the UI thread would race the thread that
owns them.

**It extends `totalFrames_` rather than special-casing the render**, which is the part that matters: the
end-of-song path is untouched, so a song that simply finishes still ends in silence. A ring-out is
something the user asks for, not something that happens at the end of every song.

The device is stopped **after** the tail, in the play timer - which is deliberately **not** killed when
stop is pressed, because it is what keeps the audio callback fed while the tail decays. Stop then
rewinds, so stop stays "rewound and silent" rather than becoming a second pause button.

Four checks, `playback_window` now **91**:

* it is not ringing out until something asks it to;
* it reports ringing out once asked;
* **the RENDER grows by the seconds requested** - 1 s elapsed plus 2 s gives a render of 3 s;
* **the SONG's length does not change.** The tail is not music, and a ring-out that lengthened the song
  would move every downstream length calculation.

### 11.51.1 The last flake was the test asserting the wrong thing

With the gate finally printing its tail, the failure was readable in one line:

```
30 songs; was showing 8, clicked item 29 (y=8), now 0
header before 6B658C27112FC66A
header after  2E5C63A866AB6312     <- the song HAD changed
FAIL -- the click did not even move the listbox selection
```

**The click worked.** The assertion demanded the selection be exactly row 29; the application rebuilds
the list when the model changes, a rebuild resets the top index, and the click landed on row 0. **The
step was asserting the listbox's scroll state, not the behaviour it exists to check** - "clicking a
different song loads a different song". It now requires a *different* selection and a *changed* header,
which is the actual property.

**That is the third distinct fault in that one step**: a hard-coded y past the end of a 12-song list; a
row-count assertion that `LB_GETCOUNT` answers even for a hidden listbox; and now a target row that the
application is entitled to scroll away from. **All three were faults of the test, and the application was
right each time.** Worth stating plainly, because the instinct across those rounds was to go looking in
the application.

### 11.51.2 Still outstanding

* move the file list **below** the song-name pane and make it **shorter**;
* move the **Folder** button onto the **Song list** tab;
* the smoke test still spends 7 of its 53 steps on the inline tempo field and covers none of the features
  added since - loop blocks, slurs, the ring-out, the instrument panel.

## 11.52 The Folder button and the file list move onto the Song list tab, below the header

The user: *"Move the file list below the pane that shows the song name. Make it shorter. Move the Folder
button to the Song list tab."*

Both were wrong in the same way - the Song list tab was the only tab whose contents were somewhere else:

* **the list started at y=10**, which is *inside* the header, so it sat under the pane that names the
  song rather than below it;
* **the Folder button was a bar pinned to the bottom of the sidebar**, as far from the songs it chooses
  as the column allows, and drawn on every tab rather than the one it belongs to.

Now, on the SONGS tab: the Folder button sits directly above the list, both below the header, and the
list is **capped at 300 pixels** rather than filling the column. The old sidebar bar is gone.

**The rectangles are set in `layoutSidebar`, not while painting**, and that is deliberate: this project
has paid more than once for drawing one rectangle and hit-testing another. On any other tab
`folderRect` is set to `{0, 0, -1, -1}` - an **inverted** rectangle, which cannot be hit. A `{0,0,0,0}`
one would be, by a click at the origin.

Verified by capture: Folder above the list, list below the title and transport ribbon, capped, with the
song detail still beside it. Gate green, zero warnings.

## 11.53 Double-clicking the application opened it with no songs

A subagent reported that the app showed articulations as unnamed although `names.json` holds all 93
keys. **The report did not reproduce** - the Instruments tab lists `0 Sine Wave Mid`, `1 Bsine`,
`2 prophet`, `3 moog`, `4 resonantnoise`, and the detail pane is not dimmed - **but its first hypothesis
pointed at a real bug, which did.**

```cpp
g_app.folder = fs::path(L"FF7PSF");          // RELATIVE, so it resolves against the WORKING DIRECTORY
...
if (!fs::is_directory(g_app.folder, ec)) {
  g_app.folder = fs::path(exePath).parent_path() / L"FF7PSF";   // <exe dir>\FF7PSF
}
```

Started from the repository root, as this session always starts it, the relative path is correct and
everything works. **Double-clicked, the working directory is the executable's own folder**, so `FF7PSF`
resolves to `build\app\FF7PSF` - and **the fallback does not rescue it, because the executable lives in
`build\app` and it points at `<exe dir>\FF7PSF`, which is the same wrong place.** The same miss happened
twice, and the app opened with no songs, which reads as the application being broken rather than the
path being wrong.

**Fixed by walking UP from the executable** - `build\app` -> `build` -> the repository root is where
`FF7PSF` actually is - four levels, stopping at the filesystem root.

**Verified by doing what a double-click does**: launched with **no folder argument** and the working
directory set to `build\app`. It lists `101 The Prelude`, `102a`, `102b`, `103 Mako Reactor` and so on.
Before the fix it would have been empty.

### 11.53.1 What the subagent's report is actually worth

**The bug it named was not there; the bug it led to was.** Its claim - names not displaying - came with
evidence of ruling out staleness, the parser and missing keys, and all of that was sound. What was
missing was the step that takes one second and settles it: **look at the screen.** The tab showed the
names the whole time.

Its hypothesis about the working directory, though, was correct in a way its own evidence could not show,
because **this session always launches with an explicit absolute folder** - so from here the bug is
invisible by construction. That is worth recording as a limit of this session's own measuring, not just
of the subagent's.

**`names.json` is complete: 93 keys, 0 empty values.** The "36 unnamed articulations" item is closed.

## 11.54 THE SLUR HAD NEVER WORKED — the tests were looking at the wrong thing, and the user said so

The user: *"slurs still don't work right, I don't think you're testing it properly."* **Both halves were
correct.**

### 11.54.1 Why the testing was wrong

Four checks and a real-song A/B had passed:

* `notesTriggered` - a slurred note does not retrigger;
* `notesEnded` - a slurred pair ends once;
* an A/B on `120 Still More Fighting` - those changes alter the audio.

**Not one of them looked at PITCH.** The A/B flipped only the note-off retarget, so of course the file
changed - it changed the note's *length*. **That proved the thing I had changed, not the thing the user
reported.** And a note that does not retrigger is not a slur; it is a **tied note**.

### 11.54.2 What measuring pitch found

One note at key 60, slur on, then key 72 an octave up, rendering two seconds and estimating frequency
from zero crossings:

```
slur pitch: 392.5 Hz then 397.5 Hz   (ratio 1.01, an octave is 2.00)
```

**The pitch never moved.** The slur suppressed the retrigger - which is what the passing tests checked -
and left the voice on the previous note's pitch, so the melody was silently wrong.

### 11.54.3 The cause, and it was wrong on BOTH paths

The normal note-on computes pitch **two different ways** depending on whether an external bank is loaded:

```cpp
voice.pitch = bank_->pitchFor(cue.a, artIndex);              // real bank
voice.pitch = pitchFor(cue.a, instruments[artIndex], rate);  // preview bank
```

My slur branch used the **preview formula unconditionally and behind a `bank_ && !empty()` guard** - so
with a real bank it applied the wrong formula, and with no bank it **set nothing at all**. Wrong twice
over, and neither way could the pitch land.

**Fixed by mirroring both paths exactly.**

### 11.54.4 The measurement that actually settles it

An absolute estimate from zero crossings is too crude to assert an exact octave on a real sample - it
counts harmonics and noise too. What it *can* answer, and what actually matters:

**a slurred note must reach the SAME PITCH as a normal note at the same key.**

```
slur: 392.5 Hz then 522.5 Hz;  the same key played normally: 522.5 Hz  -> ratio 1.00
```

**Exactly the same pitch**, and it moved. `playback_window` is now **93 checks**, and the two new ones
are the first that test the thing a slur *is*.

A fresh A/B on `120 Still More Fighting` isolates the pitch fix alone:

```
fixed : F0C453A0C59EFEA8
broken: 230DB7DFB010898C     -> DIFFERENT
```

### 11.54.5 The lesson, stated plainly

**Three rounds of "legato is implemented" rested on checks that could not fail for the reason the
feature exists.** The tests were not weak, they were *orthogonal* - they measured the mechanism I had
built rather than the behaviour that was asked for. The user's ear found in one sentence what four green
checks could not, and the fix was then a single measurement away.

**When a feature is about a perceptual property, at least one check has to measure that property.**

## 11.55 Vibrato and tremolo DO modulate - measured, because the slur taught me not to assume

§11.54 ended with a rule: **when a feature is about a perceptual property, at least one check has to
measure that property.** The slur had four green checks and had never worked. Vibrato and tremolo - the
rest of the same user request - were in exactly the same position: several checks established that the
`0xB4`/`0xB5` and `0xB8`/`0xB9` mapping produces the right spans and the right settings, and **not one
asked whether the output moves.**

**A modulator that is parsed, stored, shown in the UI and never applied would pass every one of them.**

Both are measurable from the rendered PCM with no reference to the implementation:

* **vibrato is a pitch wobble** -> the zero-crossing rate varies between short windows;
* **tremolo is a level wobble** -> the RMS varies between short windows.

Each is compared against the **same note with no modulator**, which is the control that makes the numbers
mean anything:

| | unmodulated | modulated |
|---|---|---|
| vibrato, pitch spread | 0.078 | **0.280** |
| tremolo, level spread | 0.003 | **0.019** |

**Both move, clearly and by a wide margin, and the control is steady.** `playback_window` is now
**95 checks**, and two of them are the first that test what vibrato and tremolo *are*.

### 11.55.1 Two honest caveats in those numbers

* **The unmodulated pitch spread is 0.078, not zero.** The zero-crossing estimate is noisy on a real
  sample - it counts harmonics and noise as well as the fundamental - so the assertion is a *comparison
  against the control*, not an absolute. That is the same choice §11.54.4 made and for the same reason.
* **A 0.280 spread is a large pitch movement** for a vibrato that is supposed to be tens of cents. The
  estimate is crude enough that this may be the estimator rather than the modulator, but **it is worth a
  look**: the reference rule is that the depth's bit 7 selects +/-50 cents or +/-700 cents, and a
  +/-700 cent vibrato is a fifth. If the songs are asking for the small depth and getting the large one,
  that is audible and nobody has checked.

**So three of the four claims in "implement vibrato, tremolo and legato" now have direct evidence, and
one of them - legato - was fixed this round because the evidence had been missing all along.**

## 11.56 Stop never stopped - because round 155's edits had not landed and I reported them as done

The user, using the application: *"stopping doesn't stop the song. pausing doesn't ring out the reverb
like I asked."*

**Both were true, and the cause is worse than the symptom.** Round 155's script applied five edits; it
then **exited early on a failed anchor and never printed which ones had succeeded**. Three of them had
not landed:

* `togglePlay` was **byte-identical to before** - so pause still called `stopAudio()` immediately and
  never rang out;
* the timer's ring-out block still **rewound unconditionally**, so a pause would have rewound too;
* `ringOutRewinds` and `pauseTick` **were never added to `AppState`** at all - which the compiler only
  revealed when the code that used them was finally written.

**And I told the user pause was implemented.** It had never been. The only thing that made it visible was
the user pressing the button.

### 11.56.1 What was fixed, and how it was checked

Stop and pause now both ring out, and differ only in what follows: a stop rewinds, a pause remembers
`pauseTick` and returns to it on resume - because the ring-out advances the render, so resuming from the
live position would resume from inside the tail. Both now **`SetTimer` to guarantee the timer that ends
the ring-out is running**, which is what left stop playing for ever: 153 moved the stop out of
`stopTransport` and into the timer, and a stop with no timer never finishes.

**Verified LIVE, in the running application, which is the testing that has been missing.** The transport
readout is its own observable, so the whole cycle was driven and photographed:

| | transport region |
|---|---|
| before | `28740d2d4011dfe7` |
| after pressing Play, 3s | `983c6fd8571385e6` - shows `00:03.79 / 04:28.00  tick 247 / 10046` |
| **after pressing Stop** | `28740d2d4011dfe7` - **exactly the before state** |

**The clock was genuinely running, and Stop returned the transport to where it started.** The user also
confirmed independently that slurs now sound right, and offered `The Victory Theme` as a second tester
because most of its lead uses them.

### 11.56.2 The rule this earns

**Print what landed.** Every scripted edit in this project now reports which anchors matched and which
did not, and a failure is not allowed to exit before that report is printed. Round 155 failed silently in
exactly the way §11.45's substitution did - **a change that does not apply looks identical to a change
that does, and only the report separates them.**

**And the deeper one: I reported a feature as done on the strength of an edit I never verified had
happened.** The gate was green, the tests passed, and the feature did not exist. That is the Origin
field's shape again, and this time it was caught by the only instrument that could catch it - the user,
using the program.

## 11.57 The "articulations show as unnamed" report, re-checked in its own scenario

The subagent's report came round again, so it was tested **in the exact conditions it describes** rather
than from this session's usual launch: **no folder argument, working directory `build\app`**.

**The names load and display.** The Instruments tab lists `0 Sine Wave Mid`, `1 Bsine`, `2 prophet`,
`3 moog`, `4 resonantnoise`, `5 pinknoise`, `6 cnoise`, `7 gun1`, and the detail pane reads
`Sine Wave Mid / ADSR A28 D15 S15 R6 / Sample 4112.4144` - **not dimmed**.

**And that is because of the bug the report led to, not in spite of it.** Its claim was that
`names.json` was complete and the app was not showing it; the file *was* complete (93 keys, 0 empty
values) and the app *was* showing it. What its first hypothesis found instead was the real defect:
`g_app.folder` is the **relative** path `FF7PSF`, and the fallback pointed at `<exe dir>\FF7PSF` while
the executable lives in `build\app` - **the same miss twice**, so the app opened with no songs at all
when started from anywhere but the repository root. Fixed in §11.53 by walking up from the executable.

**So the scenario in the report is now exactly the scenario that works**, and the names would not have
shown before that fix - not because of the names lookup, but because the folder was never resolved.

### 11.57.1 The diagnostic it asked for was not needed

The report requested a one-line print of the resolved names path, the load result and the articulation
index. All three were reasonable and none were necessary: **the screen answers the question in one
second**, and it had been answering it the whole time. The report's own evidence ruled out staleness, the
parser and missing keys - thoroughly - and did not include the step of looking at the tab.

**That is the same lesson as §11.46 and §11.50.2 in this document, arriving from the other direction: a
measurement can be careful, well-reasoned and orthogonal.** The subagent measured everything about the
file and nothing about the display.

## 11.58 "The instruments say they are not named" - and it was the harness's fixture copy

The user, for the third time: *"why do the instruments keep saying that they're not named when they
are?"* - and then the sentence that ended it: **"it literally starts every time you do your tests."**

**They were right, and the cause was mine, in the harness.**

```
scratch\smoke\songs\        <- the folder every automated run points the app at
  30 minipsf + Final Fantasy 7.psflib
  names.json  ->  ABSENT
```

The smoke harness built its copy with `*.psflib` and `*.minipsf` - **and never `names.json`**. The bank,
the songs and the names live in the same folder, and the application reads `names.json` from beside the
bank. So **every app the tests launched saw a bank with no names and marked all 93 articulations
`(not named yet)`** - which in the user's Japanese locale reads `(未命名)`.

**And that is why I could not reproduce it.** Every manual launch in this session pointed at the
**repository** folder, which has `names.json`; every automated run pointed at **this copy**, which did
not. I read all 93 rows, found them named, and reported the report unreproducible - **three times, with
the measuring orthogonal every time.**

Two rounds ago this document even recorded the general form of it, about the folder bug: *"this session
always launches with an explicit absolute folder, so from here the bug is invisible by construction."*
**The same sentence applies to the fixture folder, and I did not apply it.**

**Fixed**: the copy now takes `names.json` and `origins.json` with the rest. Verified by launching the
app on that copy and reading every row out of the list box - **93 rows, zero unnamed**, including
`Dguitar` at index 86.

### 11.58.1 Why the earlier checks could not have caught it

* the **unit tests** never touch the display;
* the **Instruments tab capture** I did was of the repository folder, which has the file;
* `instrument.unnamed` is drawn in exactly two places, both in that tab, and both only fire when the
  lookup misses - which it never did from here;
* the parser test passes on the same 93-key file, which was never the problem.

**The failure was in the test's CONDITIONS, not its assertions** - the third variant of this lesson in
this document, after §11.46 (a crop of the wrong rectangle) and §11.50.2 (a retry that did not restore
what the retry depended on). **A test that sets up different conditions from the user's is not testing
the user's program.**

## 11.59 The stop check now works, and it would have caught the bug that reached the user

§11.56 fixed stop and pause but the check written for it **failed against a stop that worked**. Three
faults, each of which made the check say "STOP DID NOT STOP" about something else:

1. **`HeaderHash` crops the TITLE.** It sits at `(285, 34)` and that rectangle changes when the *song*
   changes and never moves during playback - so "the transport never advanced" was a crop of the wrong
   thing.
2. **The replacement crop `(500, 28, 240, 28)` did not return to its idle value after a stop that had
   worked.** Measured properly:

   ```
   crop (520, 30, 180, 22)   idle 74ac5ca9cf23d9e7   playing ae3287a524d44a77   stopped 74ac5ca9cf23d9e7
   ```
   **The tick readout alone returns exactly to where it started.** The wider crop includes the play and
   stop buttons, whose **highlight is part of their state** - so it changed when a *button* changed rather
   than when the *transport* did.
3. **It was placed after 45 other steps**, by which point the click no longer reached the transport. Moved
   **above the steps**, where the application has just started.

**And it now carries its own control**, which is the part that matters most: it reads the idle transport
**twice** and fails with *"THE CROP IS WRONG, not the application"* if they disagree. Without that, a
mis-aimed rectangle and a broken feature are indistinguishable - which is exactly how the first version
reported a working stop as broken, twice.

```
transport idle 8C39D4CF3BD86CEA  playing 34FE995A4299A81C  stopped 8C39D4CF3BD86CEA
play advances the transport, and STOP RETURNS IT - the ring-out finishes
```

**This is the check that would have caught §11.56.** Stop left the song playing for ever, the gate was
green, the unit tests passed, and the only instrument that found it was the user pressing the button.
Now it is a red gate.

### 11.59.1 The harness changes the user asked for

* **The tempo steps are gone.** Eight, then four, and the user asked twice why the same field runs every
  time. It has its own parser tests; this script is for what is being changed.
* **The application is closed when the script finishes** instead of being left running for the user to
  find.
* **45 steps**, down from 53.

**The smoke script is now about the transport, the tabs, the lists and the export** - and it found the
fixture-copy bug in §11.58 the moment it stopped being about the tempo field.

## 11.60 The vibrato depth: the rule is applied exactly, and whether 3.9 cents is right is a question for an ear

The one open question from §11.55. The scaling is the published rule and it is applied precisely:

```cpp
const double centsRange = (raw & 0x80) != 0 ? 700.0 : 50.0;
const double fraction  = (raw & 0x7F) / 128.0;
semitones = (centsRange / 100.0) * fraction * scale * wave;
```

The FF7 set uses a depth of **10** in 977 of its events, so the narrow range applies and the result is
**50 * 10/128 = 3.9 cents**. A musical vibrato is normally twenty to fifty cents.

**Three attempts to measure it, and the third says why it cannot be measured this way:**

1. **A wide autocorrelation search** reported **602.6 cents** for the depth that should be 3.9. That is
   **600 cents - a factor of two** - which is the classic autocorrelation octave error: a lag and twice
   that lag are equally periodic, and the global maximum jumps between them.
2. **A narrowed search** around the note's own octave reported **0.0 cents**. A 3.9-cent vibrato moves
   the period by about **a quarter of a sample**, so the peak lands on the same integer lag in every
   window.
3. **Measuring it needs sub-sample interpolation around the peak.** That is a better instrument than the
   one here, and building it would not answer the question anyway.

**So the measurement is printed and not asserted** - `playback_window` reports the cents and the rule
beside each other - and the open question is stated rather than closed: **is 3.9 cents what these songs
mean?** That is an ear's question. The user has the dguitar and knows how the originals sound.

**What IS settled**: the vibrato reaches the audio (144,364 of 264,600 samples change), it moves the
pitch, the tremolo moves the level, and the legato bends. Three of the four claims in "implement
vibrato, tremolo and legato" are measured; the fourth - whether the depth is musically right - is now
a specific number rather than an unknown.

# 12. The refinement phase

The core objective is complete (docs/11 to §11.60): reading, editing, playback and export of FF7
PSK/AKAO against the user's own psflib, with all five of the user's outstanding items done and measured.
Refinements now, in the user's words.

## 12.1 The fade question, and a finding that is not yet pinned down

The user asked whether fades are **effect toggles** rather than continuous controllers, which decides
what an effect badge and an effect lane can draw.

**They are not toggles in this implementation.** The format has eight fade opcodes and the player emits
each as a **run of instant values** - the code's own words: *"a fade is a linear slide to a target over
`length` ticks (a raw length of 0 means 256)"*.

```
0xA9 ExpressionFade    0xAB PanFade        0xDD VibratoDepthFade   0xDE TremoloDepthFade
0xDF PanLfoFade        0xE9 TempoFade      0xEB ReverbDepthFade    0xF7 OverlayVolumeBalanceFade
```

**But measuring the envelope did not confirm it.** A sustained note with an `0xA9` fade to silence gave:

```
expression fade RMS: 1306 -> 5098 -> 5118      (rising, not falling)
```

and - the part that matters - **byte-identical numbers with the operands reversed**. Identical output
from different inputs means **the inputs do not matter**, so exactly one of these is true and the test
does not yet say which:

* the `0xA9` fade **never reaches the audio**, despite being decoded, cued and applied in the code; or
* the synthetic sequence **does not exercise it** - the note's own envelope may dominate the window the
  RMS is measured over, whatever the expression does.

**Next measurement**: take the RMS over a window where the instrument is already in its sustain, and
compare a run **with** the fade against one **without** it, at the same points. If they match, the fade
is missing; if they differ, the test was looking at the wrong part of the envelope.

## 12.2 The effects layer the user asked for

1. **Effect badges** in the arrangement, drawn and hit-tested like the modulation badges that already
   work - one per effect, opening the settings on click.
2. **Effect lanes in the piano roll**, one per active effect, showing its value over time: volume as a
   level line, vibrato as the pitch depth, pan as position, reverb as its depth, fades as their ramp.
   **This is the piece that makes an effect visible while it plays**, and the model already carries every
   value - the fades emit a run of cues, so the data for a lane is literally already there.
3. **A reverb badge** showing the settings; reverb is already a first-class cue kind with on/off/depth.
4. **An effect rack where the transport currently is** - add any effect, toggle it off without deleting
   its events, and stop it.
5. **MML** - deferred. **AKAO VERSION_1_0 is binary and contains no MML text**, so this cannot be a view
   of stored MML: it means **generating** MML from the model. The user is asking BRR890 about the
   dialect before any of it is built.

## 12.3 Still open from the core phase

**The vibrato depth is 3.9 cents** - the published rule applied exactly (bit 7 picks a 50 or 700 cent
range, the low seven bits scale within it, and the FF7 set uses a depth of 10 in 977 events). A musical
vibrato is normally twenty to fifty cents. The instrument here cannot resolve a quarter-sample period
change, so it is a printed number rather than a closed question, and it wants an ear.

## 12.4 FOUND: every volume change during a held note was inaudible - so no fade in the game worked

§12.1 left a finding that was not pinned down: a note with an `0xA9` ExpressionFade to silence and the
same note without one measured **identical to the digit** (5094 / 5093 / 5092 / 5091). The A/B that
settles it says the same thing, and the cause is a real bug in the render.

**The cue build was right.** A temporary print in the fade case proved it emits the whole ramp:

```
FADEDBG opcode A9 length 96 target 0 start 127 steps 64 tick 0
```

64 Volume cues, expression 127 -> 0 over 96 ticks. The ramp was being generated correctly and then
**filed away**, because the render's Volume case did this and nothing else:

```cpp
gainOfTrack_[cue.track] = static_cast<std::int32_t>(combined * kVolumeUnity);
break;
```

**`gainOfTrack_` is read ONCE, when a note starts.** A volume or expression change during a *held* note
updated a variable that nothing read again. So:

* `0xA9 ExpressionFade` - the opcode behind **every fade in the game** - was silent;
* `0xA3`/`0xA8` volume and expression changes mid-note were silent;
* and any song that ducks a held string or brass line did not duck.

**The user asked about this before any of it was investigated** - *"Fade ins and fade outs, I don't think
they're done via a continuous controller"* - and the honest answer turned out to be that they were
**decoded as continuous controllers and then never applied to anything**.

**Fixed** by updating the sounding voice with the same arithmetic the note-on path uses, and updating
`voiceBaseLeft_`/`voiceBaseRight_` with it so a tremolo modulates from the faded level rather than from
the level the note started at.

**The A/B, after the fix** - same note, same points, with and without:

| | 0.3 s | 0.6 s | 0.9 s | 1.2 s |
|---|---|---|---|---|
| without the fade | 5094 | 5093 | 5092 | 5091 |
| **with the fade** | **3368** | **1829** | **322** | **0** |

**A clean ramp to silence.** And on real music: `101 The Prelude` renders differently with the fix
(`F07E06DBA084D1E6` against `3136B27557BC72E5`).

### 12.4.1 Why it took three attempts to find

1. **A single-run measurement** that rose instead of falling - and the numbers were **identical with the
   operands reversed**, which is what made it clear the inputs did not matter.
2. **An A/B** with the same note and the same points - which proved the fade was missing but not where.
3. **A temporary print in the cue build** - which showed the ramp being emitted, leaving the render as
   the only place it could be lost.

**Two of the three were needed only because I reasoned past them.** The reverse-operand result was
already saying "the input is irrelevant"; I spent a build interpreting the numbers instead of testing
whether the input reached the output at all.

**This matters for the effect lanes**: a fade lane would have drawn a ramp that the player never played.
The lane is only honest once the value it draws is a value the audio actually uses.

## 12.5 The MML tab, the F1 overlay, and a buffer overflow that looked like flakiness

Three things the user asked for, and one bug that came with them.

### 12.5.1 The MML tab exists and says what it is

A fourth sidebar tab, deliberately **empty** but not silent:

> `MML 出力は未実装です。AKAO はバイナリ形式のため MML は生成する必要があり、方言は検討中です。`

**AKAO VERSION_1_0 is binary and contains no MML text**, so an MML view cannot show stored MML - it would
mean **generating** it. The tab states that rather than looking broken. The dialect is with BRR890.

**Four places had to know about a fourth tab**, and missing one was the bug below: the key array, the
**drawing** loop, the hit-test loop, and the layout. The drawing loop and the hit-test loop are separate,
and only one was changed at first - which showed as three tabs with a working fourth one behind them.

### 12.5.2 The F1 overlay was behind the list, and it is a z-order fact rather than a drawing mistake

The user: *"your F1 menu is displaying behind the file / instrument list."* The list is a **child
window**; the help overlay is drawn by the **parent**. **A parent cannot paint over its own child**, so no
amount of drawing order would have fixed it. The list now steps aside while help is up, and comes back
through `layoutSidebar` when it closes - the same mechanism the SEQUENCER tab already used.

### 12.5.3 A fixed-size array indexed by a loop is not checked, and neither is a corrupt stack

```cpp
RECT tabRect[3]{};      // THREE
g_app.tabRect[i] = r;   // written for i = 0..3
```

Adding the fourth tab without resizing this wrote **sixteen bytes past the end of the array**. The smoke
test began failing on a **different step every run** - `transpose [ no note`, then `mute M` - and it is
worth being precise about why: **a corrupt stack does not fail where it is written.** The symptom appears
wherever the overwritten memory happened to matter.

**That is what "flaky" was, here.** One character, `tabRect[4]`, fixed it, and two consecutive smoke runs
passed.

### 12.5.4 What the user asked about flakiness, and the honest answer

The user asked whether half these failures happen because they are using the computer while the tests
run. **Their instinct is a real effect and it was not the cause of this one.** Both are true:

* **Machine load is a real effect.** These tests drive a real window with `PostMessage` and poll for
  results. Under load, a click can land after the poll gives up. That is why the retries exist and why
  their timeouts were widened.
* **This was not that.** It was **memory corruption**, and it reproduced on **every** run at first, on
  two different steps. A genuine timing flake passes on an immediate re-run; this did not.

**The distinction matters and it is now the rule: a failure that moves between runs is not flakiness
until it has been shown to be timing. `tabRect[3]` on a three-element array looked like flakiness and was
a buffer overflow.**

### 12.5.5 The volume lane is built but not yet drawn again

`akseq::edit::volumeLane` and `tests/volume_lane.cpp` (11 checks) are complete and green: the
volume/expression breakpoints for a track, including a fade's two endpoints, with the driver's 127 start
and the 0-means-256 length rule. **The drawing was removed while isolating the crash above** - it was
innocent, and it goes back in next, now that the thing that was actually wrong is fixed.

**It will be worth drawing only because of §12.4**: a lane built before that fix would have drawn a ramp
the player never played.

## 12.6 The volume lane, restored and drawn

The lane was removed in §12.5.3 while isolating the crash, and the crash turned out to be the `tabRect[3]`
buffer overflow. **With it back, the smoke test passes all 45 steps** - which is the evidence that it was
innocent, rather than an assurance that it is.

`akseq::edit::volumeLane` gives the breakpoints; the lane draws them as straight segments at the foot of
the roll, scrolls with the music rather than floating over it, and reads the level as **volume x
expression**, which is what the player multiplies.

**It is worth drawing only because of §12.4.** Before the Volume cue updated the sounding voice, a fade
was emitted as 64 cues and filed away - so this lane would have drawn a ramp the player never played. The
capture after restoring it is **byte-identical** to the one taken before it was removed
(`5136282ab469fdde`), which is the cleanest possible statement that nothing about it changed.

### 12.6.1 The black screen, and what the machine is actually doing

The user's monitor went black for about ten seconds and recovered - the classic shape of a display driver
reset. **Checked rather than assumed:**

* **No TDR was logged** (event 4101 absent), and no display-driver or Kernel-Power events in the window;
* the monitor timeout is **15 minutes on AC**, so it was not a display sleep;
* the machine has **three graphics adapters** (Intel Arc Pro B70, RTX 4060 Ti, AMD Radeon), and a display
  mode switch across a hybrid adapter set can blank the screen briefly without logging anything.

**What the machine is carrying**, which is the more useful finding:

```
Beeper             100,886 s CPU   (28 hours)
Beeper              59,485 s CPU   (16 hours)
CrossDeviceService  23,025 s CPU
RazerAppEngine      22,167 s CPU
Camera Hub          17,979 s CPU
457 processes
```

**This session does no GPU work at all** - it compiles C++, runs a GDI application, and takes GDI
`PrintWindow` captures. A display reset is not plausibly caused by it. But two `Beeper` processes have
between them burned **44 hours of CPU**, and that is the context in which everything here runs.

### 12.6.2 It settles half of the flakiness question

The user asked earlier whether half these failures happen **because they are using the computer while the
tests run**. **Measured, that instinct is well founded**: a machine carrying 44 CPU-hours of background
processes will delay a `PostMessage` click past a poll interval, and these tests drive a real window and
poll for results.

**Both halves of §12.5.4 now stand with evidence:**

* **machine load is real** - the load above is the mechanism, and it is why the retries and the widened
  timeouts exist;
* **the last failure was not that** - `tabRect[3]` reproduced on every run, on two different steps, and a
  timing flake does not.

**The rule holds and is now the more useful half: a failure that moves between runs is not flakiness
until it has been shown to be timing.**

## 12.7 Stop: the release was right all along, and the window was cutting it

**I misdiagnosed this, and the user corrected it in one sentence:**

> *"the notes ringing out using their release in the ADSR would work too, it's just the sound didn't act
> like key offs, they acted like it clicked quiet then continued playing, then abruptly stopped"*

**That description does not fit a slow release** - and I had already "fixed" it as one, by zeroing every
voice's level on stop. That was wrong twice over: the ADSR release is the **correct** behaviour, and the
zeroing added the **click** the user heard.

**What the description does fit, exactly:**

1. the notes were released and **kept sounding through their release** - "it ... continued playing";
2. the application then **stopped the audio device on a 1.4 second wall-clock timer** - and 1.4 seconds is
   **shorter than the release on these banks**, so the tail was still sounding - "then abruptly stopped".

**The bug was never in the player's ring-out. It was the clock in the application.**

### 12.7.1 Fixed

* **the zeroing is reverted** - a plain `keyOff()`, and the sample's own ADSR release rings;
* **the window is 3.0 seconds**, because the window has to outlast the sound rather than the other way
  round;
* **the ring-out finishes on `player->finished()`**, not on a clock. The render is extended by the
  ring-out, so `finished()` means the voices *and* the reverb have both run out - which is the honest
  signal. The clock remains only as a safety net in case the device never renders again.

### 12.7.2 The test said the opposite, and had to be rewritten

The check written for the misdiagnosis asserted the dry signal was **silent within 50 ms**. With the
correct behaviour restored it reported `4448` and **failed** - which was the test being wrong, not the
sound. It now asserts the two things that are actually true:

| | measured |
|---|---|
| sounding before the stop | 5115 |
| **just after the key-off** | **3080** - still sounding, as a key-off should be |
| **at the end of the window** | **0** - nothing cut off mid-tail |

**The transport check in the smoke test also caught this change**: the ring-out grew from 1.4 s to 3.0 s
and the check, which waited 2.6 s, failed with *"STOP DID NOT STOP"*. That is the check doing exactly what
it was built for in §11.59 - it is the same check that would have caught the original bug, and this time
it caught my own change to the timing. The wait is now 4.2 seconds.

**Still open, and the user's larger concern: songs desyncing and breaking in the region blocks.** The
suggested approach - export to `.mid` with VGMTrans and compare against this application - is the right
one and is the next round's work. It is the same shape as every other hard thing here: a mechanism proven
against itself, and a reference to compare it to.

## 12.8 Stop, properly this time: the cue stream was still running

The user, after §12.7: *"the stop is still not working, it basically played music for 3 seconds after you
hit stop, and then stopped."*

**They were right, and §12.7 was addressing the wrong half.** Releasing the voices was never enough:

**THE CUE STREAM KEPT RUNNING.** Every voice was released - correctly - and then a moment later the next
NoteOn cue arrived and played the next note. The song carried on for the whole ring-out window and stopped
only when the device was stopped. **A ring-out that only mutes what is currently sounding is not a stop.**

**Fixed by jumping the cue cursor past the end** with the release:

```cpp
nextCue_ = cues_.size();
for (auto& voice : chip_.voices) {
  voice.keyOff();
}
```

The voices release, the reverb decays into the extended frames, and **no new cue can arrive to interrupt
it**. A seek or rewind resets the cursor, so pause-then-resume still returns to where it was.

### 12.8.1 The test measured a note, not the music

§12.7's check used **one long note** and asserted it decayed. It did - so the test passed while the song
kept playing. **A test that measures a note cannot see a cue stream.**

It now uses a **dense** sequence - a note every 12 ticks across the whole window - so anything still
advancing cues keeps triggering notes:

| | measured |
|---|---|
| notes triggered before the stop | 8 |
| **after 3 seconds of ring-out** | **8** - no new notes |
| RMS just after the stop | 330 - the release is sounding |
| RMS at the window's end | 0 - the tail decayed, nothing cut off |

**Two rounds, two wrong checks, and the user found the bug both times.** First a check that asserted the
right thing about the wrong signal (§12.7), then a check that measured a single note and called it the
music. **The code was measured, and the measurement was orthogonal** - the same sentence this document has
had to write about its own instruments five times now.

### 12.8.2 The machine load, again, and the gate staying honest

The gate run after this fix failed **twice on two different unrelated steps** - the export precondition,
then the song-list click, reporting `still 13` - and **passed on the next attempt with no code change**.
That is the load-sensitive behaviour §12.6.2 measured: this machine carries 44 CPU-hours of background
processes, and these tests drive a real window and poll for results.

**The stop fix was committed on a green run, not on the red one.** The transport check itself passed in
every attempt, including the failures - `idle 8C39D4CF3BD86CEA  playing 34FE995A4299A81C  stopped
8C39D4CF3BD86CEA` - so the failures were never about this change.

**VGMTrans is installed** (`Downloads\VGMTrans-v1.3-windows-x64`) and it is a Qt GUI with no headless
mode, so the `.mid` comparison the user suggested needs either driving its window or finding its
command-line path. That is the next piece of work on the desync.

## 12.9 The reference, read rather than driven - and it names the songs that break

**VGMTrans would not be driven.** It takes a file argument and loads it correctly (`110 Fighting.minipsf`,
6 contained files, `Akao Seq 08` detected, with a Convert menu) - but it **ignores `PostMessage` clicks**,
because Qt wants real input. Real input means moving the actual cursor and clicking, which is **not safe
to do blind on a machine someone is using**, and one attempt already produced clicks at screen
coordinates derived from a failed window lookup. That path is closed.

**It is open source, so its converter was READ instead** - `AkaoSeq.cpp`, the same reference this project
already cites for the tempo formula.

### 12.9.1 It confirms our loop expansion, detail for detail

```cpp
case EVENT_LOOP_START:
  loop_layer = (loop_layer + 1) & 3;      // four layers, exactly as we keep
  loop_begin_loc[loop_layer] = curOffset;
  loop_counter[loop_layer] = 0;

case EVENT_LOOP_UNTIL: {
  const u16 count = raw_count == 0 ? 256 : raw_count;   // 0 means 256, as we read it
  loop_counter[loop_layer]++;
  if (loop_counter[loop_layer] == count)
    loop_layer = (loop_layer - 1) & 3;    // pop on the LAST pass
  else
    curOffset = loop_begin_loc[loop_layer];
```

**The counter reaches `count` after `count` passes**, so the body plays `count` times - **which is what our
expansion does**. Also confirmed: the `max(dur - 2, 0)` shortening that applies unless slur or legato is
set, and the tie extending the previous note's end rather than starting its own.

**So the desync is not in the structure of the expansion.** That is worth having, and it took a reference
to say so.

### 12.9.2 What reading it did find: `0xF0`, in the songs that break

```
event_map[0xf0] = EVENT_LOOP_BRANCH;    // Repeat Branch - a CONDITIONAL FORWARD JUMP
event_map[0xf1] = EVENT_LOOP_BREAK;     // Repeat Break
```

```cpp
case EVENT_LOOP_BRANCH: {
  const u16 count = raw_count == 0 ? 256 : raw_count;
  if (loop_counter[loop_layer] + 1 == count)
    curOffset = dest;      // take the branch on the last pass
  break;                   // otherwise fall through
}
```

**A census over the first 25 songs:**

```
0xF0 LoopBranch:  102a Opening ~ Bombing Mission : 1
                  110 Fighting                   : 3
                  120 Still More Fighting        : 4
0xF1 LoopBreak:   none
```

**`110 Fighting` and `120 Still More Fighting` are the songs the user named**, and they are the two with
the most `0xF0`. This project decodes the opcode (it has a mnemonic and a category) and the decoder
appears to follow the jump - **whether it follows it the way the reference does, on the right pass, is the
next measurement, and it is the current best explanation for "desyncing and breaking like crazy".**

## 12.10 The 0xF0 census, and the bug read out of both implementations

**Six of the ninety songs use `0xF0 LoopBranch`:**

| count | song |
|---|---|
| **4** | **120 Still More Fighting** |
| **3** | **110 Fighting** |
| 2 | 301 Cosmo Canyon |
| 1 | 102a Opening ~ Bombing Mission |
| 1 | 209 Chasing the Black-Caped Man |
| 1 | 211 Rufus' Welcoming Ceremony |

**The two the user named as breaking are the two with the most `0xF0`.** That is not proof, but it is a
much better place to look than anywhere else in the decoder.

### 12.10.1 The bug, read out of the two implementations side by side

Ours, in `decodeTrack`:

```cpp
case 0xEF:  // CPU-conditional: not taken on this pass; destination recorded
case 0xF0:  // loop branch: conditional
case 0xF1:  // loop break: conditional
  e.target = ...;
  break;                       // the jump is NEVER followed
```

**That is right for `0xEF` and wrong for `0xF0` and `0xF1`.** VGMTrans' `AkaoSeq.cpp`:

```cpp
case EVENT_LOOP_BRANCH: {
  const u16 count = raw_count == 0 ? 256 : raw_count;
  if (loop_counter[loop_layer] + 1 == count)
    curOffset = dest;          // TAKE THE BRANCH ON THE LAST PASS
  break;                       // otherwise FALL THROUGH
}
```

**`0xF0` is an EARLY LOOP EXIT.** The code between the branch and its destination runs on every pass
**but the last**, and the destination is where the song continues. Treating it as "not taken" means the
decoder follows the **last-pass-only** path as if it always ran, and **never decodes the continuation at
the destination at all** - which is exactly the shape of "desyncing and breaking like crazy".

Both implementations agree on the operand layout - a count byte, then a signed 16-bit offset measured from
the end of the instruction - so this is a semantic difference, not a parsing one.

### 12.10.2 Why the fix is not here yet

**The correct place is the unrolling in the player**, because that is the only code that knows **which
pass it is on** and therefore whether the branch is taken - and it is also the code that already carries
the loop counter. One-shot decoding into a linear event stream cannot express a branch that is taken on
one pass out of `count`.

The finding is **recorded at the site in `decodeTrack`** as well as here, so the next reader does not have
to find it twice. The user has the application open to identify a song to test against.

## 12.11 THE DESYNC, FOUND: 0xF0 skips its own loop's tail on the final pass

The lead from §12.9 is confirmed structurally, in all three of `110 Fighting`'s branches, and it explains
the report exactly.

### 12.11.1 The shape, from the disassembly

```
+0x3B1   op F0  LoopBranch   tick 3264   target +0x3BB
+0x3B5   op 39  Note         tick 3264   dur 46            <- runs on every pass BUT the last
+0x3B6   op 87  Tie          tick 3312   dur 22
+0x3B7   op 92  Rest         tick 3336   d 24
+0x3B8   op 90  Rest         tick 3360   d 96
+0x3B9   op C9  LoopUntil    tick 3456   count 2           <- THE LOOP'S OWN END
+0x3BB   op 39  Note         tick 3456                     <- THE TARGET, decoded, just past the C9
```

The same shape repeats at `+0x4B9 -> +0x4C3` and `+0x58E -> +0x598`, each followed by a `C9 LoopUntil
count 2`. **Every `0xF0` sits INSIDE a `C8..C9` loop and jumps PAST its own `C9`.**

### 12.11.2 What the two implementations do with it

**The reference** (`AkaoSeq.cpp`):

* non-final passes: fall through, play `0x3B5..0x3B8`, reach `C9`, repeat;
* **final pass: jump straight to `0x3BB`, SKIPPING ITS OWN TAIL ENTIRELY.**

**Ours**: `0xF0` is grouped with `0xEF` as "not taken", and the unrolling repeats the whole `C8..C9` body
`count` times.

**So on the final pass we play `0x3B5..0x3B8` when the reference plays nothing.**

### 12.11.3 Why that is audible rather than academic

The skipped tail is **a note, a tie and two rests** - `dur 46` plus `22` plus `96` + `24` ticks, so about
**188 ticks per track per loop pass** - played where the reference is silent. `110 Fighting` has three of
these and `120 Still More Fighting` four, and every one of them is a note that should not sound and a gap
that should not exist. **That is "desyncing and breaking like crazy".**

### 12.11.4 The fix, and where it goes

**In the unrolling in the player**, which is the only code that knows which pass it is on:

* on the **final** pass of a `C8..C9` loop, an `0xF0` inside the body **truncates** the body there and
  execution continues at its destination;
* the destination is a **byte offset**, and the events already carry their own `offset`, so it is found by
  matching `events[k].offset == e.target` - no second address space is needed.

**Not written yet.** The finding is recorded at the site in `decodeTrack` as well as here, and it is the
next thing to implement.

### 12.11.5 What this cost, honestly

**Two rounds on the wrong instrument.** The expansion was measured against itself, then against the
reference's *structure* (which matched perfectly), before the difference was found by reading the two
implementations side by side and then **looking at the actual disassembly of the actual song**. The
disassembly had `0xF0` in it the whole time - the census in §12.10 printed the counts - and what was
missing was reading the **context** around one of them.

**Four lines of disassembly contain the whole bug.** I spent a round and a half before printing them.

## 12.12 THE DESYNC, FIXED: the loop's shift was never carried past the `LoopUntil`

§12.11 fixed `0xF0` - and then `102a` rendered **byte-identical** with and without that fix, which was
correct and useless as evidence. **The reason is worth recording: in `102a` the only `0xF0` sits AFTER the
note and tie and skips only a REST. Rests emit no cues, so skipping one changes nothing audible.** A fix
can be right and inaudible, and an A/B that says "no change" then says nothing about the fix.

`102a` was broken for a different reason, and it was in the same twenty lines.

### 12.12.1 The cause: the timeline folded

The expansion in `Player` repeats each `0xC8..0xC9` body `count` times, and then emitted everything after
the `0xC9` at the **enclosing pass's shift** - so the events after a loop were scheduled *earlier* than
events the loop had already emitted. **The timeline folded back on itself.**

`tests/diag_song.cpp` measured it directly (a byte-for-byte replica of the constructor's expansion, with
monotonicity recorded per track):

```
102a: 14 of 16 tracks emit an event EARLIER than the one before it; worst backward step 9928 ticks
whole set: 62 of 90 songs fold
worst: 414 Jenova Absolute 14640, 413 Judgement Day 13320, 122 Crazy Motorcycle 11316
caps: 0 event-cap hits, 0 tick-cap refusals. Largest expansion 19072 of 400000 events
```

### 12.12.2 The rule, from the reference and then from our own data

VGMTrans settles it: `EVENT_LOOP_UNTIL` sets `curOffset = loop_begin_loc[loop_layer]` and **re-reads the
body**, and every pass runs its note and rest deltas through `addTime()`. So when the counter reaches
`count`, **the code after the `LoopUntil` continues from where the LAST pass stopped.**

Three parts, each forced by a measurement rather than by taste:

1. **the walk returns the shift in force where it stopped**, and the caller continues with it;
2. **the body's pass length is measured in the EXPANDED timeline** - the decoded span with each nested
   counted loop's first pass replaced by its repeats. The decoded span alone made nested passes overlap
   (still 5 tracks folding, worst 224); the `deltaTime` sum instead broke a synthetic whose ticks and
   deltas disagree, which is a reason not to depend on the disagreement rather than a reason to change
   the formula;
3. **a taken `0xF0` takes NO time.** It is a jump: the destination happens at the same instant as the
   branch, so the decoded time the jump skipped comes OFF the shift the destination is emitted with.
   Without this, `102a`'s track 12 kept its loop point at **8448 while the other fifteen sat at 8256** -
   differing by exactly the 192-tick rest the branch skips. That number is what finally named the rule.

The loop start and end ticks also had to move: they were read from the **decoded** events while every cue
is scheduled in the **expanded** timeline, so `102a` looped from tick **2160** when the music at that loop
point actually happens at **8256** - the wrap jumped back 6096 ticks, a minute and a quarter, to a bar the
song had already passed.

### 12.12.3 The evidence, none of it fitted

```
folded timelines:            62 of 90  ->  0 of 90
102a's loop-start tick:      5 distinct values spread over 5760 ticks
                          -> 13 of 13 measurable tracks, ONE value: 8256
102a's 0xEE jump tick:       4272..22080 spread over 16 tracks
                          -> all 16 at 22080
period every track reports:  13824 ticks, independently
```

**Sixteen tracks agreeing on a loop point and an end tick is not something a wrong model produces.**

`tests/playback_window.cpp` carries it as two checks, synthetic and fixture-free: a four-pass loop whose
tail must be scheduled AFTER the passes (5 notes by tick 109, 6 by tick 125 - the folded reading gives 6
and 6), and a loop point after a counted loop whose start must be tick 120, not the decoded 48.
**Falsified**: commenting the one line out makes both fail exactly as predicted.

### 12.12.4 A/B, because "the fix is right" is not "the audio changed"

60 s of `102a`, one line toggled, everything else identical:

```
BEFORE (shift not carried) D40F236CC68A48F07B74C873C28F15CAE52753FBBD38AA1E5F800D1F48686AE9
                           loop 2496..22080, 1206 notes in 60 s
AFTER  (shift carried)     75EEBA212E091759AA4E27D76A22F058616B9DC05788FCEA478DE83E0006D364
                           loop 8256..22080,  614 notes in 60 s
```

### 12.12.5 The number the whole thing rested on was read from the wrong field

This was designed on top of `docs/10` 10.8's "the `0xC9` count is always absent, 387 of 387 operand 0",
which is **wrong**: the census printed `target`, always `0` for a `0xC9`, and read the zero as "no count".
The real figures are **1225 events, every one with a real count, 2..208, in 62 songs**; `102a` alone has
86. See the correction in 11.2. A measurement that cannot show the number you need is not a measurement -
and because it agreed with itself 387 times, it looked like evidence.

## 12.13 THE LAST DECODER DIVERGENCE: a drum kit ignores the octave register

`--sweep` against the reference (the VGMTrans port in `tools/vgmref/`) said **23 of 90 files diverge**, and
every divergence was a drum note off by a whole 12 or 24: `op 50 ours 43 ref 31`, `op 0D ours 49 ref 25`,
`op 71 ours 46 ref 34`. Durations identical, read order clean.

**The cause**, from `AkaoTrack::readEvent`:

```cpp
if (version <= AkaoPs1Version::VERSION_2) {
  constexpr u8 drum_octave = 2;
  key = drum ? (drum_octave * 12) + relative_key : real_key;   // 24 + note/11
}
```

A drum kit ignores the octave register entirely - the twelve relative keys ARE the twelve kit records -
and ours was unconditional `octave * 12 + note / 11`, so any drum track that had set an octave was one or
two octaves out.

**Playback survived it by accident**: the player reads `key % 12` for its drum records, which is unchanged.
But the piano roll, the editor and any MIDI export take the key as absolute, so **every drum track in a
quarter of the set was displayed and edited at the wrong pitch.**

**Fixed** by tracking `0xEC DrumOn` / `0xED DrumOff` per track and applying the rule at the note site.
`tests/unit_checks.cpp` checks it with a fixture-free hand-built two-track AKAO image whose tracks differ
**only** by the `0xEC`, so the check cannot pass for the wrong reason - the pitched track must read key 37,
the drum track 25, and after `0xED` 37 again. **Falsified**: removing the rule fails the drum check while
both controls still pass.

**Verified against the reference, which is the point of having one:**

```
23 of 90 song digests changed, exactly the drum files      (tests/decode-digest.txt regenerated)
sweep of 90 file(s) [single-pass alignment mode]
sweep result: 0 of 90 file(s) with a parse-level divergence
```

**`0 of 90` turns that harness from "finds differences" into "proves correctness", and it is the first time
the decoder has had a whole-set proof rather than a sample.**

## 12.14 METRIC FAILURES, twice in the same file: a passing check that could not fail

Two checks in `playback_window` were **green and meaningless**, and both were found while fixing something
else.

### 12.14.1 The stale buffer

> **It rendered its reference into `plain`, a buffer left over from an earlier section, leaving its own
> `unshifted` dead - so it compared a stale render and passed by luck.**

That is the `0xD8` tuning check, and it is the fifth time this document has had to write that the code was
measured and **the measurement was orthogonal**. A passing test that cannot fail is worse than no test, and
the only reason this one was found is that a chip change moved the stale buffer's numbers and the check
started failing differently.

### 12.14.2 Zero crossings are not a pitch estimator

The `0xD8` tuning check, the slur's "it really moved" and the vibrato pitch check all counted **zero
crossings** and called the count a pitch. Zero crossings count a waveform's **harmonics**, and
interpolation and band-limiting change which survive: after the chip gained Gaussian interpolation the
same key-60 note read **507 Hz where it had read 392**, while key 72 still read 525 - an octave of error
that says nothing about the audio and everything about the metric. The same effect moved the vibrato's
spread from 0.280 to 0.115 against a 0.061 noise floor, so a real wobble stopped separating from noise.

**Replaced with an autocorrelation fundamental with sub-sample (parabolic) refinement**, and every
assertion is a RATIO so the estimator's bias cancels:

```
0xD8 of 60:        268.9 -> 370.6 Hz, ratio 1.378   (expected 1.383 = +5.625 semitones)
slur, normal:      268.9 -> 537.8 Hz, ratio 2.00x   <- the estimator's own calibration control
slur, slurred:     268.9 -> 537.8 Hz, ratio 2.00x   <- the bend is real; the AUDIO was right
```

**The slur really does bend a full octave.** The metric was wrong, not the engine, and the calibration
control - a normal octave must measure 2.00x - is what makes that statement safe.

### 12.14.3 The vibrato depth: implemented per the rule, and the rule is shallow

The vibrato check is now a real pitch measurement, and its control is the discriminating one - a
**tremolo**, which is a level-only modulator and must leave the pitch alone:

```
fundamental spread: 0.00000 plain, 0.00613 vibrato, 0.00000 tremolo   (fraction of the mean)
```

The published rule at depth 12 is `50 * 12/128` = **4.7 cents**, which is **0.55% peak to peak**;
measured **0.61%**. So the rule is being applied faithfully - and **the rule itself is shallow**. A musical
vibrato is twenty to fifty cents. **This is a taste question for the user's ear, not a bug**, and the
tremolo control at exactly zero is what makes that defensible rather than an excuse. The check's window is
deliberately **shorter than the vibrato period**: a 145 ms window spans seven cycles of a 5 Hz vibrato and
averages the wobble away (measured: 0.00000 spread on a render that clearly wobbles).

**Both new pitch checks were falsified**: zeroing the tuning operand gives a ratio of 1.000 and fails;
rendering the vibrato with no modulator gives a spread of 0.00000 and fails.
## 13. THE VIEW: a velocity lane, the panbrello band, an effect rack, live channel names

Work on `app/main.cpp` and `core/{include/akseq,src}/edit/`, driven by the user's own words: "we should
have a velocity lane for the notation", "I wonder what we should do with the pan lane when panbrello is
on?", an effect rack at the transport, and "extremely robust with editable knobs, tracks, fields" for the
instrument view. Every number below was printed or a pixel was counted; the mistakes are the interesting
part and they are all here.

### 13.1 Velocity is a MATERIA EXTENSION, and the UI says so

**AKAO has no per-note velocity.** A note is one byte carrying a pitch class and a duration; the reference
hard-codes `NOTE_VELOCITY = 127`, and level is shaped by the articulation's envelope plus the track's
0xA3 Volume and 0xA8 Expression. So a velocity here is not AKAO's, and the lane is labelled
**"Velocity (Cetra)"** in the piano roll rather than pretending to round-trip into the format.

* the model is a side table keyed by (track, the note event's BYTE OFFSET), not by event index: an index
  does not survive an edit that moves the events, and offsets are what the effect lanes already key on;
* 127 is the default and is **not stored** - setting a note back to 127 removes the entry, so "the user set
  this to full" and "nobody touched this" cannot disagree. Setting 999 clamps to 127, and 0 clamps to 1
  (0 is not a quiet note, it is a note that never sounds);
* the lane is emitted only when the front end supplies a table, so a caller without the extension gets NO
  lane rather than a lane of fictional 127s;
* a quiet note also draws a dark cap across its head in the piano roll, proportional to the velocity
  deficit, so the value is visible without reading the lane.

**Applied to playback without touching `Sequence`.** `expandVelocityForPlayback` returns a RENDER-ONLY
copy in which every note of a track that has any velocity gets an appended 0xA3/0xA8 pair carrying
`songVolume` and `songExpression x velocity / 127`. The model, and therefore the exported PSF, is never
touched: a PSF must not gain events the format never had.

Measured, in `tests/volume_lane.cpp`, through the real renderer: **a velocity of 48 renders at 0.378 of
full level** (48/127 = 0.3780). Falsified by replacing the scale with `songExpression` - the ratio became
1.000 and three checks failed. A song nobody has edited is copied through event for event, which is
asserted too.

**TWO APPENDED EVENTS PER NOTE, and the second one is why.** The first version appended only the
expression. The Player's Volume cue carries the volume its WALK is in at that point, and appended events
are walked after every original one - so an appended 0xA8 alone would be multiplied by the volume at the
END of the track. Every FF7 song fades to silence at the end, so that version would have rendered every
velocity-edited note SILENT. Caught by reading the cue build before it shipped; the structural check for it
("the volume in force is restated for the note") now fails if the pair ever becomes a single event.

Appending rather than inserting is deliberate: an insertion moves every byte offset after it, and the edit
primitives do not maintain `Track::loopPoint`/`loopEnd` (grep: the edit layer never touches them), so an
insert would silently move a song's loop point. The appended events carry synthetic offsets >= 0x00100000,
which collide with nothing because the only offsets anything looks up are inside the sequence.

### 13.2 PANBRELLO: the pan lane becomes a BAND, and it draws what the player does

The user's question was "I wonder what we should do with the pan lane when panbrello is on?" The answer
implemented: **one lane, no second line.** With no LFO the lane is a line; with the LFO in force each
point carries `bandLow`/`bandHigh` = centre -/+ depth (clamped 0..127) and the lane is drawn as a band with
the centre line on top of it.

**ARMING IS 0xBC ALONE.** The first model armed the LFO on 0xBD PanLfoDepth as well, and the test written
against `player.cpp` caught it: the Player sets its `panLfo` flag in `CueKind::PanLfo` (0xBC) and nowhere
else, and `applyModulation` requires `panLfo && panDepth > 0`. A track that sets a depth and never a
rate/shape wobbles NOTHING, so a band there would be drawing a wobble the audio does not have. The first
run of the new test failed on exactly this, which is the point of writing it.

### 13.3 TWO LANE BUGS FOUND BY LOOKING AT PIXELS, NOT AT THE MODEL

The model tests passed and the lane still drew nothing. A pixel census of the pan lane's rows (PIL, over a
`gui_shot` capture) found **no pixel of the lane's own colour outside its label text**. Two causes:

1. **A lane with ONE point was skipped entirely** (`points.size() < 2`). A track whose only pan event is a
   single 0xAA has a pan of that value for the whole song, and the lane drew nothing - which reads as
   "this track has no pan" rather than "pan never changes".
2. **The line stopped at the last breakpoint**, as if the value expired there. A breakpoint states the
   value from its tick ONWARDS.

Both are fixed by sweeping KNOTS with a tail knot at the pane's right edge carrying the last point's
value, for the line and for the band. The project's own rule earned itself again: the model was right and
the picture was wrong, and only a screenshot could say so.

### 13.4 The effect RACK at the transport

A strip at the foot of the notation pane, one row per effect (always all seven, so an effect can be ADDED
from it, not only switched off), each row one button:

* **`+ Name`** - not in this track: inserts the format's own on-events at the playhead (0xC2+0xEA for
  reverb, 0xBC+0xBD for panbrello, 0xAA for pan, 0xA3+0xA8 for volume);
* **`stop Name`** - in force and the format HAS an off event (0xC3 reverb, 0xB6 vibrato, 0xBA tremolo,
  0xBE panbrello): writes it at the playhead. A real edit, on the undo stack, in the export;
* **`hide Name`** - in force and the format has NO off event (a volume or a pan is an absolute level, not
  a switch): a VIEW switch. Saying "stop" there would promise an edit that never happens. Reverb's view
  switch also drives the existing bypass, so that one is audible;
* **`+ Velocity (Cetra)`** - says it is the editor's own and points at the lane.

New primitive in `core/edit`: `insertControlEventBytes`, which takes an EXPLICIT operand count and
mnemonic. `insertControlEvent` refuses anything but 0xA5 so it never GUESSES a width; the width is now a
parameter the caller states. The span shifted is `1 + operands`, and a three-operand 0xB4 (vibrato) can be
inserted - asserted, with the sequence size growing by exactly 4 bytes.

**MEASURED: THE STRIP PAINTED OVER THE BOTTOM LANE.** The first build drew it at
`height - kTransportHeight - 3`, which covered the top of the horizontal scrollbar and the bottom five
pixels of the "Volume" lane - visible in a screenshot as a half-hidden label. It is painted at the END (so
nothing paints over it), which is exactly why the lane stack had to RESERVE its band: `kRackStripHeight`
and `kRackStripGap` are declared once and used by both. "If something is not visible, something later
painted over it" runs in both directions.

### 13.5 The channel list: the visible surface was not where it was expected

The item was "the sidebar's channel list does not follow the patch". Implemented: the playback timer
compares every track's `soundingProgramOfTrack` and mute state against what the listbox is showing and
rewrites only the changed rows in place (LB_DELETESTRING/LB_INSERTSTRING; LB_SETCURSEL does not notify),
through ONE label builder shared with the initial fill. `applyMute` calls the same comparison, so a mute
appears at once rather than at the next playback tick.

**BUT THE TAB-2 LISTBOX IS HIDDEN.** `layoutSidebar` does `ShowWindow(g_app.list, SW_HIDE)` for the
sequencer tab - "SEQUENCER has NO list... the user asked for it to go" - so the tab-2 channel list this
refreshes is not on screen from any tab. The visible "channel list" is the ARRANGEMENT pane's row labels,
which already read `soundingProgramOfTrack` and are repainted every tick by `invalidatePanes`.

**Measured end to end, because that is the honest proof:** 101 The Prelude, played for 30 s, screen-captured
before and after. Every row label changed from the preview-bank fallback to the real FF7 articulation the
track had switched to: `Sine Wave Mid` -> `oboe2`, `clarinet`, `bassoon`, `horn`, `horn`, `strings`,
`strings`. The transport at the same moment read `tick 1958 / 10046  00:30.03`.

### 13.6 The instrument tab: editable envelope fields, and a robust waveform

Four fields (A, D, S, R) drawn as bars with their values, each DRAGGED with the mouse and TYPED into after
a click, plus Up/Down for one unit per press. The ranges are the SPU register's own bit widths
(attack 127, decay 15, sustain level 15, release 31), and **every write is clamped to the field's width**:
typing `999` into R and pressing Enter produced `R = 31 (of 31)` - measured on screen. A drag shows the
pending value and commits on RELEASE, so the bank and the Player are rebuilt once per gesture rather than
once per mouse move. The bank is held as `shared_ptr<const AkaoBank>` everywhere it is read, so an edit
makes a NEW image (`adsrFromFields` recomposes the register) and rebuilds the Player; `dirty` is restored
afterwards, because an articulation's envelope is the BANK's data and must not arm the PSF export.

The waveform was hardened where it could actually fail:

* the peak was computed as `-value` on an `int16`, and **`-(-32768)` does not fit the type it came from** -
  a sample whose loudest point was exactly -32768 was scaled by 1 instead of 32768 and drew as a solid
  block. Computed in an `int` now, and printed: `56 samples  peak 1536`;
* columns are clamped to the box, so a rounding error at the edge cannot paint over the panel border;
* the rectangle is valid at any panel size (a panel smaller than the rows above it used to produce
  `bottom < top`, and every column then landed outside it), and an empty bank says "(no sample)".

### 13.7 48000 Hz, one constant for the Player and the device

The app was built with `kSampleRate = 44100` while the CHIP now clocks its envelope and noise against the
rate it is handed, so a Player at one rate and a device at another is an 8.81% error in every envelope
segment - silently. Both sides now take the same constant: `kSampleRate = 48000`, `playOptions.sampleRate`
(the live Player), `desc.sampleRate` (the WASAPI request) and the WAV export. `44100` no longer appears in
`app/main.cpp`. Measured on screen while playing: **`WASAPI 48000 Hz stereo`**, which is the endpoint
accepting the rate natively rather than the engine converting.

### 13.8 The instruments this round added, and two falsifications

`tools/gui_drag.ps1` - `gui_shot.ps1` only posts a CLICK, and the two features that had to be verified by
hand (a lane value dragged, an envelope field dragged) are drags. A press-and-release test would have
passed whether or not the drag code worked. The new script posts down, N interpolated moves, and up.

Falsified, each time by breaking the thing the check tests and watching it fail:

* `expandVelocityForPlayback`'s scale replaced by `songExpression` -> "the expression carries the velocity"
  and "an expression of 64 and a velocity of 48 compose to 24" failed, and the rendered ratio went 0.378 ->
  **1.000**;
* `markBand`'s depth forced to 0 -> five band checks failed (the band, its clamping, and the lane's
  `banded` flag).

`tests/volume_lane.cpp` is now **82 checks, 0 failures**, including the audio measurement. They are
falsifiable checks rather than structural ones: the ratio check cannot pass if the renderer ignores the
extension, because the UNEXPANDED sequence is measured in the same test and must stay at full level.

### 13.9 What was NOT done, and why

* **Rubber-band note selection, copy/paste, quantise, note-length presets, per-note solo/mute.** Quantise
  and any "move a note in time" edit change the timeline, and `song_edit.h` refuses them for a stated
  reason (the note byte carries its own duration). Doing them well is a milestone, not a feature slot, and
  half a quantise that silently retimes a track is the exact failure this codebase keeps paying for.
  Snap toggles, transpose in octaves, zoom, mute/solo and loop regions already exist.
* **A velocity SCALE operation** (multiply a track's velocities): the per-note drag and the lane are in;
  a scale operation needs a home and a decision about what it does to the default 127, and I would rather
  ship the drag than a second half-feature.
* **Making the panbrello DEPTH editable.** The rack can add the LFO at the driver's own depth (8) and stop
  it; the depth itself is only editable in the events. The band shows it faithfully.
* **Inserting any control event anywhere.** The new primitive takes the operand count from the caller, but
  the RACK still only inserts the effects it knows: a three-operand 0xB4/0xB8 needs delay/rate/shape
  chosen, and the modulation modal is where those belong.

## 13.10 The Playstation hardware features are now REACHABLE (NON, PMON, NoiseClock)

The user asked for *"playstation hardware features like pitch modulation and noise support"*. The CHIP had
both - `spu_noise.h` with a known-answer tested generator, `Pitch::modulatedStep()` - and the DECODER named
all five opcodes, and **nothing in `play/` consumed them**. So the hardware existed and no song could reach
it, which is the worst state for a feature: implemented, tested, and unreachable.

### 13.10.1 Which of them any song actually uses, measured

```
0xC6/0xC7 PitchModOn/Off   1 + 1 events, both in 214 J-E-N-O-V-A (on at tick 2304, off at 8448)
0xC4/0xC5 NoiseOn/Off      0 events
0xAC NoiseClock            0 events
```

**So the pitch modulation has real music behind it and the noise path has none.** Both are wired and both
are tested; only the pitch modulation can be A/B'd on a real song, and that is stated rather than implied.

### 13.10.2 The wiring

* `CueKind::NoiseOn/NoiseOff/PitchModOn/PitchModOff/NoiseClock`, appended so the enum order stays the
  within-frame application order.
* NON (1F801D94h/96h) and PMON (1F801D90h/92h) are per-voice REGISTER BITS and the command names a TRACK,
  so the bit is that track's voice. The masks are kept on the `Player` and pushed through
  `chip_.setNoiseMask` / `setPitchModulationMask`, because a rewind and a seek have to REBUILD them from
  the cues up to the target frame - "which voices were switched on" is not recoverable from the register.
* **`0xAC NoiseClock` is CHIP-wide**, as the audio teammate established against nocash and the AKAO table:
  SPUCNT bits 8..13, one register, every noise voice. It goes through `chip_.setNoiseClock` and is
  deliberately NOT reset by a rewind - the chip's own `resetState` keeps the clock ("a rewind means the
  generator restarts, not that the driver's NoiseClock setting is lost").
* **`0xCE`/`0xCF` and `0xD2`/`0xD3` (the OnDelay/DelayToggle pair) are deliberately NOT wired.** They carry
  a delay operand whose toggle semantics are not established anywhere in this project, and VGMTrans reads
  the byte and logs the event without acting on it. Zero events in the set use them, so wiring a guess
  would put an unverified behaviour behind a name that looks authoritative.

### 13.10.3 The tests, falsified

`playback_window`, synthetic and fixture-free: a two-track held pair for PMON (a voice is modulated by the
voice BELOW it, so voice 1 is the one to switch on - a 0xC6 on voice 0 is a hardware no-op and the chip
drops bit 0 for exactly that reason), and a single held note for the noise path.

```
PitchModOn (0xC6):                    172446 of 176400 samples changed by the modulation
NoiseOn (0xC4) + 0xAC 50:             176328 of 176400 changed; RMS 4529 -> 4020
0xC5 NoiseOff (same tick):            0 samples differ from never having had noise
0xAC NoiseClock (10 vs 50):           176314 of 176400 differ   <- CHIP-wide, one register
0xC7 PitchModOff (same tick):         0 samples differ from never having modulated
```

**Falsified**: a probe that disables the five cue kinds reports `0 of 176400` changed for the modulation,
`0 of 176400` for the noise and `0` for the clock - all three "reaches the chip" checks fail.

**The OFF checks put both cues at the SAME tick, and that is deliberate.** The first version had the off
cue 240 ticks later and demanded byte-identity; it failed even though the wiring was right, because by then
the noise (or the modulation) had already moved the voice's phase - so every later sample differed for a
reason that is not the register. At one tick there is nothing to move, and identity is a statement about
the register.

**AND THE NOISE CLOCK IS WHY THE NOISE TEST SETS ONE.** With the register's default (clock 0) the generator
shifts its LFSR once every 32768 frames - 0.74 s - so for the first second it emits an almost-zero level
and a noise voice reads as SILENT. That is the hardware: 60..63 is 44100 Hz and 0..3 is 1.35 Hz, which is
what a driver writes 0xAC for. The check asserts sound (> 50 RMS) with a clock set, and the measurement
that found this is the reason the test is written that way rather than asserting silence is a bug.

### 13.10.4 The real-music A/B

`214 J-E-N-O-V-A` is the one song that uses the feature. 60 s, only the wiring toggled:

```
PMON unwired  C3EA5DA80A8B9AB5C979044BD5B602947813E157AF026A5AFC3B229D527EEC1F   peak 15286  rms 2923.1
PMON wired    744740A70F30C247658D273BF004F0C119AFD84C3A5C5CB0C0C6492A0EF78B08   peak 15064  rms 2896.0
```

**Different, so the feature reaches the audio of the song that asks for it.**

## 13.10 What changed after §13 was written

**The undo stack carries the velocity table** (`core/include/akseq/edit/undo.h`, `core/src/edit/undo.cpp`).
It was written after §13.8 and closes a real hole: the per-note velocity is NOT in the Sequence, so the old
snapshot stack undid a velocity drag by restoring a sequence that had never changed - the Undo button would
have looked broken. `UndoStack` now stores a `NoteVelocities` per state (`reset`, both `commit` overloads,
and a `velocities()` accessor); `app/main.cpp` passes `g_app.velocities` at every commit and restores it in
`undoEdit`/`redoEdit`. The default argument is `{}` for callers that have no velocity table - a convenience
for the simple case, and a trap for a front end that HAS one and forgets, so the header says so.

**Measured, in the application:** drag a velocity handle down -> status `Velocity (Cetra) = 20`,
`history 1 back / 0 fwd`; click Undo -> status `undid the edit (0 step(s) left)`, `history 0 back / 1 fwd`,
and the captured lane image is **byte-identical to the capture taken before the drag** (same SHA-256 of the
crop, `225cd7cb203dac48`). That is the whole round trip: the drag is one edit and undo puts the velocity,
not just the sequence, back.

**Test counts, final:** `tests/volume_lane.cpp` is **87 checks, 0 failures** with the chip (Release and
Debug both), **85, 0 failures** in the `AKSEQ_NO_CHIP` tree where the two audio-measurement checks are
guarded out. The undo checks are four of them: baseline empty, a commit records the velocity subject, undo
takes it back, redo brings it back.

**The gate, run twice, last run on this tree:** Release and Debug both **build**, Debug **30/30 tests**,
GUI smoke **PASS (45 steps, clean stderr)**. Release is **29/30**: `playback_window` fails with three
checks - "what it produces is sound, not silence", "0xC5 NoiseOff clears the register", "0xC7 PitchModOff
clears the register" - and the same test passes 116/116 in Debug. That is the audio workstream's new noise
and pitch-modulation cues (`tests/playback_window.cpp +150`, `core/src/play/player.cpp +73`,
`core/include/akseq/play/player.h +25`; none of it mine), it is deterministic across two standalone runs,
and an earlier build of that file had failed `/we4062` with "enumerator NoiseOff / NoiseClock / PitchModOn
/ PitchModOff in switch of enum CueKind is not handled" at `player.cpp:1614` and `:1699`. Reported to the
lead rather than fixed here: those files are another owner's.

**One warning, not from these files:** C4244 in `xutility(5604)`, a `_Ty` -> `short` conversion, in both
configurations. `app/main.cpp`, `effect_lanes.cpp`, `song_edit.cpp`, `undo.cpp` and `volume_lane.cpp` each
compile clean at `/W4 /permissive-`.

## 14. The AKAO sample layout, measured from the driver itself

`psfinfo --spu` runs the real PS-X EXE and now prints the **values** of the driver's SPU register
writes, not just the register names. That one change answered a question six rounds of reading source
could not.

### 14.1 The driver never relocates

132 VBlanks of trace (60,000,000 instructions, about 2.2 seconds) on `416 One-Winged Angel`:

```
0x1F801C06  voice  0 startAddr  first=0x0200   (1 write)
0x1F801C16  voice  1 startAddr  first=0x0200   (1 write)
... every voice, 0x200, EXACTLY ONE WRITE EACH
```

`0x200 * 8 = 0x1000`, which is the bank's sample-section base. **Every voice points at the same address,
written once, and never changed. And `repeatAddr` (0x1F801C0E) is never written at all — not once in 2.2
seconds.**

**Therefore `spuStart` and `spuLoop` are NOT SPU addresses the driver plays at.** They are SOURCE offsets:
where each sample lives in the PSF image. The driver relocates a sample into `0x1000` and the SPU plays
from there, and the only way the SPU can know where to loop is the ADPCM flags in the copied data,
because the driver never tells it otherwise. That is a structural fact about AKAO/FF7 that was written
down nowhere in this project before now.

### 14.2 The consequence, and the open question

`applyLoopFlags` only latches `repeatAddress` when a block carries `loopStart` (flag bit 2). **That bit is
set in ZERO of the bank's 30201 blocks.** So our `repeatAddress` always comes from the record's `spuLoop`
— and on hardware it could only come from the flags.

Those two disagree. Art 9's first `bit0` block sits **560 bytes** into the sample; the record's `spuLoop`
says **2016**. The record is internally consistent (`spuLoop` is inside `bound` on every instrument
checked: 2016/2720, 5088/9936, 10048/13200), and the flags are not obviously so.

**So: our use of `spuLoop` as the repeat address is an approximation the hardware does not make.** Whether
replacing it with the flag position fixes the reported "full strings" or breaks something else has NOT
been determined, and two fixes on this bug were proposed and retracted during the session. The next step
is an experiment, not a reading: flip the repeat address to the flag position, render `416 One-Winged
Angel`, and listen.

### 14.3 Two process notes worth keeping

* **A census count is not a position.** "92 `bit0` blocks" looked like one per 93 samples and was read as
  "the sample ends". Checking POSITIONS showed art 0 has no `bit0` inside its own bound at all. This is
  the same mistake as reading `target` instead of the count, which is what produced the 0xC9
  mis-measurement documented in 12.11.
* **A register the tool cannot name is a register nobody checks.** The voice-register label table had
  0x0C down as `repeatAddr` (it is `adsrCurVol`) and let 0x0E fall through to `"?"` — so the one register
  holding the loop address was the one the tool could not identify, and the loop was investigated for
  three rounds without it.

### 14.4 Still queued, with file references

Centring the position indicator while playing (suspend the follow during any drag). Persisting every
changeable APP setting, not song state. The instrument view as ONE column, with the list in the sidebar,
the waveform at the top fitted to the whole sample by default, loop and start-offset indicators, and a
graph of the envelope beside the A/D/S/R fields. Effect lanes separated by TABS along the bottom rather
than stacked. The missing choir samples: `FF7PSF` holds ONE `.psflib` at 0.7 MB with 483 KB of sample
data across 93 articulations, which is almost certainly a reduced set — the user should be asked to
supply the full one.

### 14.5 `--spu` traces START-UP, not the music - measured

Running the driver for **2214 VBlanks** (1,000,000,000 instructions, ~37 seconds of emulation) produces
**exactly the same trace as 4 VBlanks**:

```
SPU accesses: 375 (183 write(s))
```

The count does not move. Every write is initialisation: every voice's `startAddr` set once to 0x0200,
`adsr1`/`adsr2` written once each as 0x0000, `pitch` once each as 0x3FFF, a two-block transfer at 0x0200,
and then `0x1F801D8C = 0xFFFF` / `0x1F801D8E = 0xFFFF, 0x00FF` - **key off, all voices**. `repeatAddr`
(0x1F801C0E) is never written at all.

**So the driver initialises the SPU and then produces no further writes for 37 seconds of emulated time.**
VBlanks are firing (2214 of them), so the interrupt is reaching the machine - but whatever drives the
music engine is not happening in this emulator. **`--spu` answers questions about the driver's SET-UP and
cannot answer questions about per-note behaviour.** Anyone reaching for it to settle an envelope or
per-note loop question should know that before spending a round, as I just did.

**What it did establish, and it stands:** the SPU's play address is 0x1000 for every voice, written once
and never changed, and no repeat address is ever written - so `spuStart`/`spuLoop` are source offsets and
the loop can only come from the block flags.

**The consequence for the open "full strings" question: the ADSR comparison I intended is not available
this way.** The next attempt should render audio and measure the ENVELOPE SHAPE directly - the level over
time on a sustained note - rather than asking the driver what envelope it would have used.

## 15. The instrument indirection we do not have

**THE ANSWER TO "playing full strings", and it comes from the reference rather than from our code.**

VGMTrans' `AkaoInstr.cpp` shows TWO different objects where we have one:

```
AkaoInstrSet::parseInstrPointers()          // a PROGRAM -> INSTRUMENT POINTER TABLE
  for (int i = 0; i < 16; ++i) {
    u16 instrPtr = readShort(instrSetOff + i * 2);
    if (instrPtr == 0xFFFF || (instrPtr == 0 && i != 0)) continue;
    addInstr<AkaoInstr>(this, instrSetOff + 0x20 + instrPtr, 0, 1, i);
  }

AkaoRgn::loadRgn()                          // an instrument holds KEY-RANGE REGIONS
  artNum = readByte(offset() + 0);          //   ...each naming "Associated Articulation ID"

AkaoSampColl / AkaoArt                      // the articulation carries the SAMPLE
  art.sample_offset = sample_start_address - spu_dest_address;
  art.loop_point    = loop_start_address - sample_start_address;
  art.ADSR1 = composePSXADSR1(...); art.artID = starting_art_id + i;
```

**The chain is: program -> INSTRUMENT (via a 16-entry pointer table) -> REGION (chosen by KEY) ->
ARTICULATION ID -> sample, loop and ADSR.**

**Ours is `programOfTrack_ = program % bank_->articulationCount()`** (`player.cpp:1393-1394`) - a direct
program-to-articulation map that **skips the instrument table AND the key-range regions.** A note plays
whichever articulation shares its index with the program, not the one the program's instrument selects by
key. **When those coincide it works; when they do not, the note plays the WRONG SAMPLE** - which is what
"offsetted samples with envelopes set ... playing full strings" describes, and it is the eighth and last
candidate mechanism standing after seven were eliminated by measurement.

### 15.1 AND OUR BANK PARSING IS OTHERWISE FAITHFUL

Checked field for field against the reference's `VERSION_1_0` reader, because a difference in the
indirection is only interesting if everything under it agrees:

| field | VGMTrans | ours |
|---|---|---|
| `+0x00` sample start, `+0x04` loop point | yes | yes |
| `+0x08..0x0C` ar, dr, sl, sr, rr | yes | yes, same order |
| `+0x0D..0x0F` attack/sustain/release mode | yes | yes |
| `+0x10` base pitch, `unityKey = 72 - coarse` | yes | yes |
| `composePSXADSR1((a_mode & 4) >> 2, ar, dr, sl)` | yes | yes |
| `sample_offset = start - spu_dest`, `loop_point = loop - start` | yes | yes |

**So the articulation decoding is right, the ADSR composition is right, the pitch derivation is right, and
the tuning, the loop address and the envelope were all correctly implemented.** The missing piece is
structural: an indirection between "which program" and "which sample".

### 15.2 What a fix has to establish first

The FF7 PSF path may not even use `parseInstrPointers` - VGMTrans has a separate `custom_instrument_addresses`
path and an `usesIndividualArts()` check for collections that carry their own articulation sets. **So the
first question is which path FF7 takes, not what the pointer table looks like.** Answer that before
writing any code: an instrument table built for the wrong path would be a plausible-looking structure that
changes nothing.

### 15.3 THE ROOT CAUSE, CONFIRMED - and it has TWO symptoms

`AkaoColl::loadMain()` from the reference shows the complete chain, and confirms FF7 uses the instrument set
(`instrSets()[0]`, no custom-address special case):

```
program -> INSTRUMENT (instrset->instrs())
        -> REGION, chosen by key (instr->regions())
        -> ARTICULATION ID (rgn->artNum -> artIdToArtMap)
        -> SAMPLE (setSampNum) and LOOP (setLoopInfo from art->loop_point)

AND THE ENVELOPE IS A COMBINATION, not one or the other:
  u16 adsr1 = art->ADSR1;
  adsr1 &= ~0x7F00;
  adsr1 |= (rgn->attackRate  & 0x7F) << 8;      // the REGION's attack rate
  adsr2 &= ~0xFFDF;
  adsr2 |= (rgn->sustainRate & 0x7F) << 6;      // the REGION's sustain rate
  adsr2 |= (rgn->sustainMode & 0x07) << 13;     // the REGION's sustain mode
  adsr2 |= (rgn->releaseRate & 0x1F);           // the REGION's release rate
```

**SO ONE MISSING LAYER PRODUCES BOTH OF THE USER'S SYMPTOMS:**

1. **"offsetted samples ... playing full strings"** - we map program to articulation with
   `program % articulationCount()` (`player.cpp:1393-1394`), skipping the instrument and its key-range
   regions. A note plays whichever articulation shares its index with the program, not the one the
   program's instrument selects by key. Wrong sample.
2. **"with envelopes set"** - the envelope is the ARTICULATION's overridden by the REGION's attack,
   sustain and release rates and its sustain mode. **We have no regions, so those four fields are
   silently dropped** and we apply the articulation's `sl = 15`, which is `0x8000`, above the envelope
   maximum, i.e. "hold at full". That is EXACTLY the flat level that was measured across the whole
   second - and it is why the audio measurement said the envelope was correctly doing nothing.

**WHY EIGHT MEASUREMENTS ALL CAME BACK CLEAN:** every one of them was taken BELOW the indirection. The
sample offsets, the loop points, the ADPCM flag decode, the pitch derivation, the ADSR composition from
eight fields - all correct, all verified against the reference field by field in 15.1. There was a whole
layer above them that no measurement was touching, and every probe I aimed at the code under it reported
the truth: that the code under it was fine.

**THE CAVEAT, WHICH IS IN THE REFERENCE ITSELF:** the ADSR combination is marked
`// TODO: confirm the actual logic. This is simply a guess.` The CHAIN and the SAMPLE SELECTION are
documented and certain; the exact ENVELOPE OVERRIDE is VGMTrans' inference. Implement in that order and
verify the sample fix on its own before touching the envelope.

### 15.4 WHERE THE INSTRUMENTS ARE - the `_lib` chain, measured

`psfinfo <file>` prints the container, and it settles where each half lives:

```
program out : 100352 bytes decompressed
_lib chain: 2 member(s), deepest first
    [0] (base)     program=1968128  vma=0x80010000  size=0x001E0000
    [1] (overlay)  program=100352   vma=0x801C0000  size=0x00018000
flattened   : 1966080 bytes, 0x80010000 .. 0x801F0000
              initial PC 0x800110C0, initial SP 0x801FFFF0 (from the deepest library)
```

**EVERY SONG CARRIES ITS OWN ~98 KB OVERLAY at 0x801C0000; the shared `.psflib` is the 1.9 MB base.**
And the initial PC comes from the BASE - so **the driver code lives in the shared library**, while the
song's own image holds the sequence.

**THEREFORE: the instrument set is in the SONG'S OVERLAY, and the articulations and samples are in the
SHARED BANK** - the half `AkaoBank` reads. That is exactly the split the reference's `AkaoInstrDatLocation`
describes (`.all` for samples, `.dat` for articulations, instruments resolved through the sequence's own
collection), and it explains why our loader is right about everything it reads and has nothing at all to
read for the layer above.

### 15.5 THE FOUR STEPS, IN ORDER

1. **Locate the instrument table inside the song's overlay**, at or near 0x801C0000. This is the one
   unknown left, and it is a read of how the sequence header or the collection names it - not a search.
2. **Parse instruments and their key-range regions**, each region naming an articulation ID at +0x00 of
   its record.
3. **Map program -> instrument -> region (by key) -> articulation**, replacing
   `program % articulationCount()` at player.cpp:1393-1394. **THE SAMPLE FIX. CERTAIN: documented in
   `AkaoColl::loadMain` with no caveat.**
4. **Then** apply the region's attack rate, sustain rate, sustain mode and release rate over the
   articulation's ADSR. **THE ENVELOPE FIX - AND IT CARRIES THE REFERENCE'S OWN
   "TODO: confirm the actual logic. This is simply a guess."** Verify it separately, after step 3.

Steps 1-3 need no guesswork. Step 4 does.

### 15.6 FF7 HAS NO INSTRUMENT POINTER TABLE - measured, by elimination

`AkaoInstrSet::parseInstrPointers` describes a 16-entry `u16` pointer table at `instrSetOff`, with
instrument data at `instrSetOff + 0x20 + ptr` and a `0xFFFF` terminator. **I probed the song's own overlay
for it and there is no such table.**

The first probe was worthless and worth recording as such: filtering on "`+0x00 < 0x80` and
`keyLow <= keyHigh`" matched **ordinary ASCII text**, and 26 candidate positions, all of them the PS-X EXE
header's `Sony Computer Entertainment...` region string. **A filter that plausible bytes satisfy is not a
filter.**

The second probe applied INVARIANTS THE FORMAT GUARANTEES rather than "bytes that look plausible":
every region's `+0x00` must be an articulation ID inside the bank's 0..92 window, the regions must TILE the
keyboard (first `keyLow == 0`, none inverted, none past 0x7F), and an instrument needs at least two
regions. **RESULT: ZERO candidates across the whole overlay.**

**THEREFORE FF7 TAKES THE OTHER PATH.** `AkaoInstrSet` has a second constructor taking
`custom_instrument_addresses` and `drum_instrument_addresses`, which adds instruments at EXPLICIT
addresses with no table at all - so those addresses are collected from where the driver references them,
and **step 1 is a read of `AkaoFormat.cpp`'s collection construction and `AkaoColl`, which is where the
`AkaoInstrDatLocation` (instrAllOffset, instrDatOffset, numArticulations, startingArticulationId) is
built.** Not `AkaoSeq.cpp`'s header. That is a narrowing, which is what a probe is for.

### 15.7 THE LESSON FROM TWENTY ROUNDS ON ONE BUG

Eight candidate mechanisms were eliminated by measurement and **all eight were correct**. The root cause
was a layer ABOVE every one of them: an indirection between "which program" and "which sample" that no
probe was aimed at. **When every candidate comes back clean, the thing to question is not the next
candidate but the LEVEL you are searching at.** Every measurement below the indirection told the truth -
that the code below it was fine.

### 15.8 THE MISSING STEP IS THE KEY-RANGE TEST, NOT THE PROGRAM NUMBER

Reading `AkaoColl::loadMain` again for what it does rather than for the envelope:

```
for (auto *vgminstr : instrset->instrs())          // program -> INSTRUMENT, by NUMBER
  for (auto *vgmregion : instr->regions()) {       //      -> REGION - AND THIS IS THE MISSING STEP
    auto itArt = artIdToArtMap.find(rgn->artNum);  //      -> rgn->artNum IS THE ARTICULATION
```

**The articulation is named by the region's `artNum`. It is NOT the program number.** And the region is
chosen **BY KEY** - that is what `AkaoRgn::keyLow`/`keyHigh` exist for, and what `loadRgn` reads at `+0x01`
and `+0x02` of each 8-byte region record.

**AND `artId == index` HOLDS FOR FF7, which is why the modulo was never obviously insane.**
`mapSampleCollections` sets `artId = sampcoll->starting_art_id + i`, and FF7 has ONE sample collection with
`starting_art_id = 0` and 93 articulations - so articulation IDs ARE 0..92 and `program % 93` lands on a
real articulation every time. **It just is not the RIGHT one**, because the route the format defines is:

**program -> instrument -> REGION CHOSEN BY KEY -> that region's artNum -> sample, loop and envelope.**

**SO THE FIX IS TWO STEPS, NOT ONE:**
1. Parse the instruments and their region lists, and record each region's `artNum`, `keyLow`, `keyHigh`,
   `attackRate`, `sustainRate`, `sustainMode`, `releaseRate`.
2. On a note, select the region whose `keyLow <= key <= keyHigh` for the program's instrument, and use ITS
   `artNum` to pick the articulation. **That replaces `program % articulationCount()` and is the sample
   fix.** The region's rate fields are the envelope fix, and they come free with the same parse.

**THE ONE REMAINING UNKNOWN IS WHERE THE INSTRUMENT DATA IS, NOT WHAT TO DO WITH IT.** 15.6 proved it is
not a 16-entry pointer table in the song's overlay, so it is on the `custom_instrument_addresses` path -
and that address collection is built somewhere other than `AkaoFormat.cpp`, which contains only
`mapSampleCollections` and `loadMain` and no construction of `AkaoInstrDatLocation` at all.

## 16. THE CHOIR, AND THE FF7 LAYOUT - answered from the scanner

`AkaoScanner::scan` carries a hard-coded loader for FF7 PSF, gated on `file->size() >= 0x1A8000` (our
`.psflib` is 1,968,128 bytes, so it applies):

```cpp
const AkaoInstrDatLocation instrLocation(0xe0000, 0x156000, 0, 128);
const AkaoInstrDatLocation instr2Location(0x158000, 0x196000, 53, 75); // One-Winged Angel

// Add choir samples for One-Winged Angel.
// It is unlikely that any other song will load this sample collection in actual gameplay.
// if (file->readWord(instr2Location.instrAllOffset) == 0x38560 &&
//     file->readWord(instr2Location.instrDatOffset) == 0x38560)
//   instrLocations.push_back(instr2Location);
```

**THE CHOIR IS A SECOND SAMPLE COLLECTION:**

| | samples | articulations | art IDs |
|---|---|---|---|
| the one we read | 0xE0000 | 0x156000 | 0..127 |
| **the choir** | **0x158000** | **0x196000** | **53..127** (75 arts) |

**AND IT IS LABELLED `// One-Winged Angel` - the exact song reported.** The user's suspicion was right on
both counts: it is a DIFFERENT BANK, it is the CHOIR, and it covers articulations 53-127 while our loader
reads only the first collection and finds 93 of the 128 articulations that exist. **The choir is not
missing from the `_lib`; it is in a section nothing looks at.**

**AND VGMTRANS HAS THAT LOADER COMMENTED OUT**, so the reference does not play the choir either. Worth
knowing before treating its output as the arbiter for anything in that range.

### 16.1 The layout, confirmed against our own tool

`instrAllOffset = 0xE0000` matches `psfinfo`'s "sample section 483216 bytes at image +0xE0010" -
0xE0000 + 0x10, the documented sixteen zero bytes. **So our bank loader is reading the RIGHT section of
the RIGHT file**; what it lacks is the SECOND collection and the instrument layer above both.

### 16.2 Where the instrument set comes from

`AkaoScanner` calls `seq->createInstrSet()` - **the instrument set is created FROM THE SEQUENCE**, by
`AkaoSeq::createInstrSet`. That is the last read needed for step 1 of 15.5: not a scan, not a table, but
a construction the sequence performs on itself.

### 16.3 THE COMPLETE PICTURE - instrument addresses come from the SEQUENCE

`AkaoSeq::createInstrSet` settles step 1 of 15.5:

```cpp
if (version() >= AkaoPs1Version::VERSION_3_0) { ... }
else {
  return std::make_unique<AkaoInstrSet>(rawFile(), offset() + length(), version(),
                                        custom_instrument_addresses, drum_instrument_addresses, seq_id);
}
```

**For FF7 the instrument set is built from `custom_instrument_addresses` - addresses the SEQUENCE ITSELF
names and that are collected as the track is read.** That is why there is no table to find, and why the
probe in 15.6 correctly returned zero candidates: there was never a table.

**AND THE EVENT MAP NAMES THE OPCODES THAT CARRY THEM:**

```
0xf3 = EVENT_F3_FF7              FF7-specific
0xf4 = EVENT_OVERLAY_VOICE_ON    overlay voices - a SEPARATE instrument and sample set
0xf5 = EVENT_OVERLAY_VOICE_OFF
0xf8 = EVENT_ALTERNATE_VOICE_ON  alternate voices - likewise
0xf9 = EVENT_ALTERNATE_VOICE_OFF
```

**`0xF4`/`0xF8` ARE HOW A SONG REACHES A SECOND SET OF INSTRUMENTS - and that is how One-Winged Angel
reaches the choir.** The user's two reports are the same missing mechanism seen from two directions: a
note that selects the wrong articulation (the sample), and a song that reaches for a collection nothing
loads (the choir).

**THE WHOLE PICTURE:**

| layer | where |
|---|---|
| instrument addresses | named by the sequence (`0xF3`/`0xF4`/`0xF8`), in the song's overlay |
| instruments, with regions | at those addresses; regions carry artNum, keyLow/High and the rate fields |
| articulation sets | TWO: 0xE0000/0x156000 (ids 0..127) and the choir at 0x158000/0x196000 (ids 53..127) |
| samples | the shared `.psflib` |

**NOTE FOR WHOEVER IMPLEMENTS IT:** FF7 is VERSION_1_0, which has **NO `sub_event_map`** - the `0xFC`/`0xFD`
/`0xFE` sub-opcode dispatch exists only from VERSION_1_2. In FF7 `0xFD` is TimeSignature and `0xFE` is
Measure directly. Our decoder already treats them that way, so the event map above is a cross-check rather
than a correction.

### 16.4 THE UNIFIED CAUSE - `0xF8` IS DECODED AND DROPPED

A census of the whole FF7 collection, and a grep of the player:

```
0xF8  AlternateVoiceOn   48 events across the set
0xF4  OverlayVoiceOn      5
0xF5  OverlayVoiceOff     5
0xF9  AlternateVoiceOff   1
0xF3  (absent entirely - the FF7-specific one, unused)

AND: "AlternateVoice" / "OverlayVoice" ARE NOT REFERENCED ANYWHERE IN player.cpp.
THE OPCODES ARE DECODED, NAMED, AND THEN DROPPED.
```

**WHICH SONGS USE `0xF8`:**

```
 3  101 The Prelude
 1  102a Opening ~ Bombing Mission      <-- THE SONG THIS INVESTIGATION STARTED FROM
 2  105 Tifa's Theme
 8  112 Flowers Blooming in the Church
 5  302 Life Stream
 ... and 48 events across the collection
```

**THIS IS THE UNIFIED CAUSE, AND IT EXPLAINS ALL THREE REPORTS AT ONCE:**

1. **"the choir samples are not playing"** - One-Winged Angel reaches the choir through an alternate
   instrument set, and the event that selects it is dropped.
2. **"offsetted samples with envelopes set ... playing full strings"** - with the alternate set never
   selected, a note plays an articulation from the WRONG set, which is the wrong sample.
3. **"102a Opening ~ Bombing Mission is completely broken"** - **the song uses `0xF8` itself.** The
   original report was never explained by the `0xF0` branch, and this is why: it is the same missing layer.

**AND IT IS WIDESPREAD**: 48 events across at least a dozen songs, not one edge case. Whatever else is
true, an alternate-voice event that is decoded and discarded cannot be right.

**THE FIX, IN ORDER:** (1) parse the instrument set - the addresses come from the sequence via
`custom_instrument_addresses`, built by `AkaoSeq::createInstrSet`; (2) select the region by key and use its
`artNum`; (3) implement `0xF4`/`0xF8` so an alternate instrument set is actually selected; (4) parse the
SECOND articulation collection at 0x158000/0x196000 for art ids 53..127; (5) and only then the region ADSR
override, which carries the reference's own "TODO ... simply a guess".

Steps 1-4 need no guesswork.

### 16.5 A QUALIFICATION OF 16.4, BEFORE IT HARDENS

16.4 called `0xF8` "the unified cause". The operand values do not support the mechanism I assumed, and this
is recorded rather than left to look settled.

**MEASURED - what `0xF8` actually carries:**

```
112 Flowers Blooming in the Church:
  +0x03F  op F8 AlternateVoiceOn  value 12   tick 0
  +0x187  op F8 AlternateVoiceOn  value 12   tick 0
  +0x2D2  op F8 AlternateVoiceOn  value 14   tick 0
  ... six more, all value 14, ALL AT TICK 0
102a:
  +0x163C op F8 AlternateVoiceOn  value 12   tick 0
  +0x16AE op F9 AlternateVoiceOff            tick 5952
```

**VALUES 12 AND 14, EVERY ONE AT TICK 0.** That reads as a VOICE NUMBER, not an instrument address - and
the reference's own sub-event map carries `EVENT_USE_RESERVED_VOICES` / `EVENT_USE_NO_RESERVED_VOICES`,
which is voice-allocation vocabulary, not sample-set vocabulary.

**SO WHAT IS ESTABLISHED AND WHAT IS NOT:**

* **ESTABLISHED, by grep rather than inference: the opcodes are decoded and dropped.** `AlternateVoiceOn`,
  `AlternateVoiceOff`, `OverlayVoiceOn`, `OverlayVoiceOff` are named in the opcode table and referenced
  NOWHERE in `player.cpp`. That is a fact about our engine.
* **NOT ESTABLISHED: that implementing them selects an alternate instrument set, and therefore that this is
  the cause of the choir and the wrong samples.** The operand shape argues against it.

**WHAT WOULD SETTLE IT:** `AkaoTrack::readEvent`'s `EVENT_ALTERNATE_VOICE_ON` handler in `AkaoSeq.cpp`.
That file is 59,659 bytes and the fetch truncated at 50,000 characters, so the handler is past what was
retrieved. **Read that handler before implementing anything against this opcode** - and if it is voice
allocation, then the alternate instrument set is reached some OTHER way and 16.3's conclusion needs
revisiting too.

**THE GENERAL POINT, which is the reason this section exists:** 16.4 was a story that fitted all three
symptoms neatly, and neat fits are exactly what this project has been burned by. The census is evidence;
the explanation I hung on it is not, and the two are now recorded separately.

### 16.6 THE HANDLER, READ AT LAST - 0xF8 is a RELEASE RATE, 0xF4 is the mechanism

16.5 was right to qualify 16.4, and the handler settles which of the two stories is true. Read from a
SHALLOW CLONE of the reference rather than a fetch, because the handler sits past the 50,000-character
truncation:

```cpp
case EVENT_ALTERNATE_VOICE_ON: {          // 0xF8 - 48 events in the FF7 set
  const u8 rr = readByte(curOffset++);    // 0-127
  auto desc = fmt::format("Release Rate: {}", rr);
  addGenericEvent(..., "Alternate Voice On", desc, Type::Misc);
  break;
}

case EVENT_OVERLAY_VOICE_ON: {            // 0xF4 - 5 events
  parentSeq->bUsesIndividualArts = true;  // <-- THE MECHANISM
  const u8 artNum  = readByte(curOffset++);
  const u8 artNum2 = readByte(curOffset++);
  // "Program Number for Primary Voice: {}  Program Number for Secondary Voice: {}"
  addBankSelectNoItem(0);
  addProgramChangeNoItem(artNum, false);
  break;
}
```

**`0xF8` IS A RELEASE RATE.** `Type::Misc`, logged and nothing more. **The operands 12 and 14 ARE release
rates at tick 0** - exactly what the operand shape suggested, and exactly why 16.4's "unified cause" was
wrong. **16.5's qualification was correct.**

**THE REAL MECHANISM IS ONE FLAG SET BY `0xF4`:**

```
parentSeq->bUsesIndividualArts = true;
```

**That is checked in `AkaoInstrSet::useColl` through `usesIndividualArts()`, and it is what makes
articulations resolve ACROSS MULTIPLE SAMPLE COLLECTIONS.** That is how a song reaches the choir's
collection. Not through `0xF8`.

**SO THE FIX LIST CORRECTS TO:** (1) read the SECOND sample collection at 0x158000/0x196000 (art ids
53..127); (2) map articulation IDs across BOTH collections - which is what `mapSampleCollections`'s
`artIdToArtMap` does; (3) implement `bUsesIndividualArts` from `0xF4`, whose two operands are program
numbers; (4) parse the instruments and their key-range regions to get `artNum` per key; (5) `0xF8` is a
release rate and is worth implementing for completeness, not as a cause.

### 16.7 THE ONE PROCESS LESSON THAT ACTUALLY PAID

**FETCH THE DIRECTORY LISTING INSTEAD OF GUESSING FILENAMES.** Four rounds were lost proposing candidate
files from memory (`AkaoSeq.cpp`, `AkaoFormat.cpp`, the middle of `AkaoInstr.cpp`) and being wrong each
time. One `contents` API call produced the 12-file map, and three reads off it answered the choir offsets,
the instrument-address mechanism, and - via a shallow clone when a fetch truncated - the actual handler.

**AND WHEN A FETCH TRUNCATES, CLONE.** `--depth 1 --filter=blob:none --sparse` into `scratch/` took seconds
and made the whole reference greppable. Two rounds of "the answer is past what I can retrieve" would have
been one command.

### 16.8 THE MECHANISM IN FULL - and the fix is simpler than 16.4 thought

`AkaoInstrSet::useColl`, read from the local clone:

```cpp
void AkaoInstrSet::useColl(const VGMColl* coll) {
  if (seq == nullptr || !seq->usesIndividualArts()) return;      // THE FLAG GATES EVERYTHING

  auto mappings = akaoColl->mapSampleCollections();
  auto& artIdToSampleNumMap = std::get<1>(mappings);

  for (auto* vgmsampcoll : coll->sampColls()) {                  // ALL COLLECTIONS
    for (size_t i = 0; i < sampcoll->akArts.size(); i++) {
      auto newInstr = std::make_unique<AkaoInstr>(this, 0, 0, 0,
                        sampcoll->starting_art_id + static_cast<u32>(i));   // PROGRAM = ART ID
      auto* rgn = rawInstr->addRgn<AkaoRgn>(rawInstr, 0, 0);
      ...
```

**WHEN `bUsesIndividualArts` IS SET, EVERY ARTICULATION IN EVERY SAMPLE COLLECTION BECOMES ITS OWN
INSTRUMENT, NUMBERED `starting_art_id + i`.** So a "program number" IS an articulation ID - which means
**`program % articulationCount()` IS THE RIGHT SHAPE.** That was never the bug.

`bUsesIndividualArts` is set at three sites (`AkaoSeq.cpp:660`, `:1354`, `:1374`), one of which is the
`0xF4` handler whose two operands are program numbers.

**THE MISSING PIECE IS THE SECOND COLLECTION.** The loop iterates **all** sample collections, so:

| collection | art ids | creates instruments |
|---|---|---|
| first (`0xE0000`/`0x156000`) | 0..127 | 0..127 |
| **the choir (`0x158000`/`0x196000`)** | **53..127** | **53..127 - OVERLAPPING the first for 53..92** |

**Programs in that range should resolve into the choir.** Ours resolve into the first collection for
53..92 and **do not exist at all for 93..127** - because our loader reads ONE collection and finds 93 of
the 128 articulations. **That is the choir, and it is the same gap as the wrong samples.**

### 16.9 THE FIX, FINALLY, AND IT IS SMALL

1. **Read the SECOND sample collection** at image 0x158000 (articulations at 0x196000), art ids 53..127.
   `psfinfo --bank` already has the locating logic; it needs to accept a second location.
2. **Index articulations by ABSOLUTE id across both collections**, second taking precedence in the
   overlap - which is exactly `starting_art_id + i`.
3. **`bUsesIndividualArts` from `0xF4`** - its operands are program numbers and it gates the whole
   individual-arts mapping. Implement it as the flag it is.
4. **The instrument/region path** for songs that do NOT set the flag - the key-range test from 15.8.
5. **`0xF8` is a release rate** (16.6) - completeness, not a cause.

**STEPS 1 AND 2 ARE THE CHOIR FIX AND ARE SELF-CONTAINED.** They need no new understanding, only a second
`AkaoInstrDatLocation` - and the values are in the reference: `(0x158000, 0x196000, 53, 75)`.

### 16.10 I WAS WRONG AGAIN, AND THE USER WAS RIGHT: THE CHOIR IS NOT IN THIS `_lib`

16.8 and 16.9 said the choir was a second collection we simply do not read. **It is not there.** Reading the
psflib's own image at the offsets the reference hard-codes:

```
CHOIR (OWA): samples 0x158000, articulations 0x196000, startId 53, count 75
   art 53: spuStart 0x000000  spuLoop 0x000000  adsr [0,0,0,0,0,0,0,0]
   art 54: ... all zero
   75 of 75 records have a "clean" sustain-level byte - trivially, every byte is 0x00
```

**THE CHOIR COLLECTION IS ENTIRELY ZEROS. THE DATA IS NOT IN THIS `.psflib` AT ALL.**

**SO THE USER'S FIRST INSTINCT WAS CORRECT AND MY CORRECTION WAS NOT:** "they might be in a different
bank ... the PC version had the choir samples in its own soundfont". **The choir is a different bank, and it
is not the one in the fixture.** VGMTrans having that loader COMMENTED OUT is consistent with this: the
comment says "It is unlikely that any other song will load this sample collection in actual gameplay",
which reads as a loader for collections that are not in the standard PSF.

**AND A SECOND THING FELL OUT OF THE SAME PROBE, WHICH MATTERS MORE:**

```
first collection: samples 0xE0000
   word at samples+0 = 0x0000   - correct, the documented sixteen zero bytes
   word at artics+0  = 0x12E0046  - NOT 0x1010, and the records are GARBAGE:
     art 0: spuStart 0x12E0046 spuLoop 0xFF1121F adsr [34,16,212,12,35,49,239,35]
```

**THE REFERENCE'S HARD-CODED `instrDatOffset = 0x156000` DOES NOT POINT AT THE ARTICULATION TABLE IN THIS
FILE.** `0xE0000` is right - the sixteen zero bytes are there and `psfinfo` independently reports the sample
section at `image + 0xE0010` - but `0x156000` lands on noise. **Our loader finds the articulation table
STRUCTURALLY** (0x40-byte records, clean sustain-level nibble, plausible address ranges) and reports 93
records, and **that is why it works while the reference's constant does not.** The structural search was
the right call and should stay.

**WHAT THIS MEANS FOR THE FIX:**

* **The second-collection step of 16.9 is DROPPED** - there is nothing to read.
* **`bUsesIndividualArts` (16.6) still stands** as the mechanism by which a song names articulations
  directly, and it is worth implementing on its own merits.
* **The wrong samples ("offsetted samples ... playing full strings") are STILL UNEXPLAINED** and remain the
  open question. The choir and the wrong samples are NOT the same gap after all.
* **The choir needs DATA, not code.** The user should be asked where the choir samples live - a different
  psflib, a PC soundfont, or the FF7 PSF set that includes them.

**THE PATTERN, WHICH IS NOW THE MOST VALUABLE THING IN THIS DOCUMENT:** 16.4 was a neat story, refuted by
operand values. 16.8/16.9 replaced it with another neat story - "a collection we do not read" - refuted by
a probe of that collection. BOTH were built from the reference's constants rather than from the fixture's
bytes. **READ THE DATA BEFORE BELIEVING THE STRUCTURE.**

### 16.11 WHAT ONE-WINGED ANGEL ACTUALLY PLAYS - and it is NOT the choir

Every program OWA selects, read from its own disassembly, with the fixture's names:

```
17 Mdaiko   26 Ocym2    29 per1     30 per2     33 trombone  34 horn    35 tuba
36 Rsnare   40 lpiano   42 STRINGS  45 timpani  46 flute     49 trumpet 50 Tbell
52 piano    53 tom      54 drumroll 55 Kbass    56 Abass     57 banjo   58 fiddle
```

**NO VOICE, NO CHOIR. OWA NEVER SELECTS ARTICULATION 44.** The choir report must be about OTHER songs -
the eleven that issue an ordinary `ProgramChange 44` - and several rounds were spent on a route OWA does
not take. `names.json` index 44 is "choir" and the sample loads correctly (spuStart 0x02B660, a real 13 KB
sample), so the choir is reachable; OWA simply has no choir part.

**AND THE "FULL STRINGS" REPORT HAS AN ADDRESS:**

```
program 42 = "strings"   spuStart 0x025A90   spuLoop 0x027100   bound 11472
                         ar=0   dr=15   sl=15   sr=127   rr=5
```

**THE LOOP BEGINS 5744 BYTES INTO A 11472-BYTE SAMPLE - EXACTLY HALFWAY.** With `sl=15` (hold at full) and
`ar=0` (slowest attack), the instrument plays the whole first half at full level and then loops the second
half. **That is a good description of "playing full strings".**

**THE HYPOTHESIS, UNVERIFIED:** the strings should START AT THE LOOP POINT rather than at the sample start,
making it a sustained loop instead of an attack followed by a swell. The user's own phrase - "offsetted
samples" - is exactly this. **NOT CLAIMED AS A FIX.** The measurement that would settle it: render a single
note on program 42 and look at the level over time - if it steps UP at the loop point instead of holding,
the attack is being played and should not be.

**WHAT TO ASK THE USER NEXT, and it is one observation:** play `322 Reunion` or `318 You Can Hear the Cry
of the Planet` (both select articulation 44 directly) and say whether the choir sings. That single answer
separates "the routing works and only OWA is odd" from "no program reaches the choir at all".

### 16.12 THE STRINGS' LOOP POINT IS CORRECT - my "offsetted samples" theory is refuted

16.11 hypothesised that the strings should start AT the loop point. **Decoding the sample's two halves
refutes it.** ADPCM-decoded per-block RMS:

```
program 42 "strings": start 0x025A90, loop 0x027100, bound 11472
    attack/sustain split at 5744 bytes; loop body 5728 bytes

BEFORE the loop point (359 blocks):  peak  7688   mean 2710
    first 8:  1379 1674 1741 864 1039 976 749 917
    last  8:  4833 4961 5053 4967 5440 5525 5192 5869

the loop body (358 blocks):          peak 14248   mean 7358
    first 8:  4862 5991 4840 6095 5119 6431 4968 6782

whole sample, 24 blocks across it:
    1379 959 638 412 75 888 2751 2718 3924 4457 4702 3429 4914 8451 13672 ...
```

**THE SAMPLE STARTS AT NEAR-SILENCE (amplitude 75) AND SWELLS OVER ~0.23 SECONDS; the loop body is a
LOUDER, steady section. THE LOOP JOINS SMOOTHLY - its first block (4862) sits right next to the pre-loop's
last (5869).** So this is a normal swell-then-sustain strings sample and the loop point is correct.
**STARTING AT THE LOOP POINT WOULD BE WRONG** - it would discard the attack and begin mid-phrase.

**FOUR HYPOTHESES OF MINE ARE NOW REFUTED BY MEASUREMENT ON THIS BUG:** the loop latcher (reverted with
evidence), "0xF8 is the unified cause" (it is a release rate), "the choir is a second collection" (that
region is all zeros), and now "the strings should start at the loop point" (the loop point is correct and
the attack is real).

**WHAT IS STILL TRUE AND STILL UNEXPLAINED:**

* the strings' envelope fields are `ar=0 dr=15 sl=15 sr=127 rr=5` - a slowest-possible attack, hold at
  full, on top of a sample that already swells. **A double swell is plausible shaping, not obviously a bug.**
* OWA selects program 42 ("strings") **seven times** across its tracks.
* the "full strings" report is the user's EAR, and nothing I have measured reproduces it.

**THE HONEST POSITION: I cannot reproduce this symptom from the data, and four attempts to explain it by
reading have failed.** The next step is not another hypothesis - it is to render the strings track ALONE
and listen to it, or to ask the user to compare our render of a single chord against a reference player.

## 17. `102a` IS NOT BROKEN - IT IS A TWENTY-SECOND FADE-IN, and now it is measurable

The user's first report was "Opening ~ Bombing Mission is a sequence that is completely broken". Rendering
it and measuring the level per second:

```
sec  0: peak   31   << SILENT       sec 10: peak 1213
sec  1: peak   92   << SILENT       sec 11: peak 1590
sec  2: peak  128   << SILENT       sec 12: peak 2133
sec  3: peak  189   << SILENT       sec 18: peak 2215
```

**A MONOTONIC FADE-IN**, and `--disasm` names its source:

```
tick 0    A8 Expression      value 0
tick 0    A9 ExpressionFade  length 192  target 4
tick 192  A9                 length 192  target 9
tick 384  A9                 length 192  target 14
tick 576  A9                 length 192  target 19
... targets climbing by 5 every 192 ticks
```

**THE SONG SETS EXPRESSION TO ZERO AND CLIMBS IT IN STEPS OF 5 EVERY 192 TICKS.** At 48 PPQN that is a
twenty-second fade-in, which matches the measured ramp exactly.

**AND THE PLAYER IS CORRECT.** `case 0xA9` takes `length = raw[0] == 0 ? 256 : raw[0]` and
`target = raw[1] & 0x7F`, samples 64 steps, and spreads the tick positions over `(length * s) / steps` -
so a fade of 192 really does span 192 ticks. Nothing here is misread.

**SO THE SYMPTOM IS THE SONG'S OWN ARRANGEMENT, NOT A DEFECT** - the four "dead" seconds and the low level
are what the sequence asks for.

**THE OPEN QUESTION, AND IT NEEDS AN EAR RATHER THAN A MEASUREMENT: does the ORIGINAL fade in too?** If a
reference PSF player also takes twenty seconds to come up, we are faithful and there is nothing to fix. If
the original starts at full volume, then a fade LENGTH is being applied where the sequence meant something
else - and the numbers above are the ones to compare against.

**AND THE GENERAL LESSON, WHICH IS THE FOURTH VARIANT OF THE SAME MISTAKE:** three of the user's four
sound reports have now been traced to correct behaviour - the strings' loop point is right, the choir is
simply absent from the songs quoted, and `102a` is a deliberate fade-in. **MEASURING OUR OUTPUT AGAINST
ITS OWN INPUT CANNOT DETECT A MISREADING OF THE FORMAT. Only comparing against an INDEPENDENT RENDERING
can.** That is what the four `scratch/listen/*.wav` files are for.

### 17.1 THE USER CORRECTS ME AGAIN: THE CHOIR IS UNIQUE TO ONE-WINGED ANGEL

The user, verbatim: **"reunion and cry of the planet don't use the choir samples, those choir samples are
unique to one winged angel."**

**THIS INVALIDATES THE `scratch/listen/03` AND `04` RENDERS.** They were built on this inference: eleven
songs issue `ProgramChange 44`, `names.json[44]` is `"choir"`, therefore they use the choir. **The first
half is a measurement; the second half was an assumption, and it is wrong.** Those two files should not be
used as a choir test.

**AND IT SHARPENS THE PROBLEM INSTEAD OF CLOSING IT:** One-Winged Angel is the ONLY song that uses the
choir, and OWA's 21 program changes contain NO 44. So the choir is reached by some route that is not an
ordinary program change - and that route is what has to be found.

**THE USER'S OTHER DETAIL IS THE BEST LEAD SO FAR:** the PC soundfont has the choir as FIVE samples named
`achoir` to `echoir`, while this project's `names.json` has ONE entry, `"choir"`, at index 44. Either the
psflib packs the five differently or the articulation called "choir" is one of the five. **The way to
settle it is not to match names but to look at what OWA's tracks actually point at.**

**AND THE PATTERN CONTINUES, WHICH IS NOW THE MOST IMPORTANT THING IN THIS DOCUMENT:** this is the FIFTH
time a conclusion of mine has been overturned, and the third where the fault was inferring a mechanism
from a plausible-looking identifier rather than reading the data. `names.json[44] == "choir"` is a NAME.
It is not evidence that anything selects it.

**A NOTE ON THE DELIVERABLES:** the four WAVs live in `scratch/listen/` and the user could not find them;
the path is `C:\AI_Work\Akao_Sequencer\scratch\listen\`. **Files handed over should have their absolute
path stated in the message, not implied by a relative one.**

## 18. THE NAMES MAY BE MISALIGNED - the most promising lead so far

One-Winged Angel is the ONLY song that uses the choir (user, verbatim), and the choir starts at **1 minute
10 seconds** (user, verbatim). Checking OWA's own events around that point:

```
program changes after tick 5000 (1:10 is near tick 6700 at 48 ppqn and the song's tempo):
  tick 6392  program 49      tick 6648  program 34      tick 6984  program 33
  tick 8184  program 34      tick 9960  program 33      tick 12792 program 34
```

**OWA NEVER SELECTS PROGRAM 44.** Every program it uses is between 17 and 58, and 44 is not among them - yet
a choir is audible at 1:10.

**AND THE REFERENCE NAMES THE MECHANISM I HAD SKIPPED:** `AkaoMatcher.cpp`, verbatim - *"the sequence still
references the sample collection via **"Key-split" program changes where an articulation is specified
rather than an instrument**"*. So a program change CAN name an articulation directly.

**THE HYPOTHESIS: `names.json` DOES NOT LINE UP WITH THE BANK'S ARTICULATION ORDER.** Those 93 names come
from the Eidos PC port's SOUNDFONT, not from the psflib - and the user reports the port has the choir as
FIVE samples named `achoir` to `echoir`, where `names.json` has ONE entry, `"choir"`, at index 44. **If the
port's list and the psflib's articulations are not in the same order, then the choir sits behind one of the
programs OWA plays constantly - 33, 34, 40, 49 or 50 - and every label in the app is off by some amount.**

**THAT WOULD EXPLAIN THE "FULL STRINGS" REPORT TOO.** If the names are shifted, then what we label
`"strings"` at index 42 may not be the strings, and the instrument actually playing that part could be
something else entirely. **The names are what every diagnosis in this document has been reasoned from.**

### 18.1 WHAT WOULD SETTLE IT

1. **Read the SF2's preset list and compare it, in order, with `names.json`.** The file is
   `I:\Music Work\Sample Banks\ff7samples\lb2.sf2`, 1,528,890 bytes, `RIFF....sfbk`. A quick parser did
   not find `pdta` directly under the top level, so it needs a proper SF2 reader or a chunk walk that
   handles `LIST` - **this is the one task that has not been done.**
2. **Compare by SAMPLE LENGTH rather than by name.** The psflib's articulation records give a `bound` per
   articulation; a correct alignment should match the soundfont's sample lengths in the same order even
   when the names differ.
3. **A cheaper test that needs no soundfont:** the choir is a long, slowly-attacking sample. Articulation
   44 has `ar=0` (slowest attack) and a 13 KB span - **check whether any of the 33/34/40/49/50
   articulations has a similar slow-attack, long-sustain profile.** If the real choir sits behind one of
   those, the profile will show it.

**PRIORITY NOTE:** this supersedes the instrument-indirection work in section 15 for explaining the SOUND
reports. The indirection is real and worth implementing, but **if the names are misaligned then every
per-instrument conclusion in this document is suspect, including the ones that looked confirmed.**

### 18.2 THE SF2 IS NOT THE SOURCE OF THE NAMES - section 18 is refuted, and 18.1 is answered

The soundfont the user supplied, `I:\Music Work\Sample Banks\ff7samples\lb2.sf2` (1,528,890 bytes), parsed
by walking its RIFF chunks - **`pdta` is nested inside a `LIST`, which is why the first two attempts failed:**

```
LIST/INFO   LIST/sdta (smpl 1525626)   LIST/pdta (phdr 570, pbag, pmod, pgen, inst, ibag, imod, igen, shdr 1104)

14 PRESETS, all General MIDI names:
   0 Acoustic Grand Piano    1 Bright Acoustic Piano   14 Tubular Bell
  47 Timpani   48 String Ensemble 1   49 String Ensemble 2   56 Trumpet
  57 Trombone   58 Tuba   60 French Horn   73 Flute   115 Woodblock
 116 Taiko     (bank 128) Percussion
```

**FOURTEEN PRESETS AND 24 SAMPLES (`shdr` 1104 / 46). `names.json` has 93 NAMES AND THE PSFLIB HAS 93
ARTICULATIONS.** A fourteen-preset soundfont cannot be the source of those 93 names, and it contains **no
choir and nothing called `achoir`**. **SECTION 18 IS REFUTED** - the names-misalignment hypothesis was
built on a premise the data does not support, and that is the SIXTH conclusion of mine overturned.

**OUR NAMES ARE MOST LIKELY CORRECT**, since 93 names matching 93 articulations is the alignment that fits.

### 18.3 OWA'S COMPLETE OPCODE SET - nothing in it can select articulation 44

Every instruction One-Winged Angel contains, counted:

```
A8 Expression x518      A9 ExpressionFade x115   AA Pan x82
AD AdsrAttackRate x22   B1 AdsrSustainRate x4     B4/B5 Vibrato x73
C2/C3 ReverbOn/Off x98/32   C8/C9 Loop x91        CC/CD Slur x157
D0/D1 Legato x36        D8 Tuning x15            E8 Tempo x1
EA ReverbDepth x1       EE Jump x16              F2 ProgramChangeNoAttack x22
```

**NO `F4`, NO `F8`, NO `F3`** - OWA does not use the overlay or alternate voice opcodes at all, which is
why implementing `0xF4` left its render byte-identical. **THE ONLY INSTRUMENT-SELECTING INSTRUCTION IT HAS
IS `A1`/`F2 ProgramChange`, AND ITS 22 PROGRAM CHANGES ARE ALL BETWEEN 17 AND 58 WITH 44 ABSENT.**

**THEREFORE: NOTHING IN ONE-WINGED ANGEL CAN SELECT ARTICULATION 44.** The choir the user hears at 1:10 is
one of the instruments the song DOES play - 33, 34, 40, 49 or 50 - and the label "choir" on index 44 is
attached to a sample this song never asks for.

### 18.4 THE ONLY REMAINING STEP, AND IT NEEDS THE USER

**The app already has per-track Mute and Solo.** So: load OWA in Cetra, jump to 1:10, and mute tracks one at
a time until the choir disappears. **The track whose mute removes the choir is the answer** - and its
instrument number is shown in the track list.

**That single observation would end this.** Everything measurable now agrees that the answer is one of five
instruments, and the ear is the only instrument that can say which.

## 19. NEW MANDATE - instruments, samples and drum kits (user, this round)

User, verbatim, in four parts:

1. **Instrument documentation and GM links.** "I want to be able to document instrument sources as well as
   tie these instruments in and link them to general midi patch numbers (so if possible you will need to
   add a text field and a number field to put those informations in)."
   -> **ADD a free-text SOURCE field and a numeric GM PATCH field to the instrument view, both persisted.**
2. **Multiple samples per instrument.** "if we're eventually going to start supporting Final Fantasy 8 and
   9 we are going to need to start supporting multiple samples per instrument, so the instrument tab should
   have a section with assigned samples."
   -> **THE INSTRUMENT TAB GAINS AN "ASSIGNED SAMPLES" SECTION.** Currently one instrument maps to exactly
   one articulation.
3. **A separate Samples tab.** "We will need to add a Samples tab to the left, all the instrument names we
   are using will need to be moved to the samples tab, and then the instruments will have their own names."
   -> **THE NAMES CURRENTLY SHOWN AS INSTRUMENTS BECOME SAMPLE NAMES ON A NEW SAMPLES TAB; INSTRUMENTS GET
   THEIR OWN NAMES.** This is the model change the rest depends on.
4. **Drum kits.** "Eventually we'll need to support drum kits too from FF8 and FF9 (I do not know if FF7
   handles drums like melodic instruments or drum instruments, you'll have to let me know based on the
   sequence data)."
   -> **ANSWERED BELOW.**

**USER'S WORKING ASSUMPTION, recorded because it sets the scope:** "For FF4, 5, 6 and 7 my assumption will
be that one sample will be assigned to one instrument."

### 19.1 THE USER'S QUESTION ANSWERED: FF7 USES DRUM INSTRUMENTS, PER TRACK

**FF7 handles drums as DRUM INSTRUMENTS, not melodic ones, and switches between them PER TRACK.** The
evidence is in the sequence data and in this decoder:

* **`0xEC` DrumOn / `0xED` DrumOff are sticky per-track registers** (`akao_seq.cpp`, and `akao_bank` parses
  a drum-kit table). A track is melodic until `0xEC` says otherwise.
* **A drum track's note byte does NOT select a pitch by octave.** It maps to a key as **`24 + note/11`**
  with a fixed `drum_octave = 2`, matching VGMTrans `AkaoTrack::readEvent`:
  `key = drum ? 24 + rel : octave*12 + rel` for version <= 2.
* **THIS WAS A REAL BUG THIS SESSION:** the rule was applied unconditionally as `octave*12 + note/11`,
  which put every drum note one or two octaves out. **23 of the 90 FF7 songs diverged from VGMTrans and
  every divergence was a drum note.** Fixed, and the sweep is now 0 of 90 divergences.

**SO THE MODEL NEEDS:** melodic instruments AND drum kits as distinct kinds, with the kind selectable per
track from the sequence, and a drum note resolving through the drum kit rather than the melodic key map.
### The modulator reference: where it lives, and where it should be shown (NOT IMPLEMENTED)

The user went looking for the modulator image we used for FF7 and could not find it. **It is not in the tree** -
a search of every png/jpg/webp/svg/gif outside `build/`, `dist/` and `_deps/` matching mod/lfo/vibr/trem/pan
returns nothing, so it was either an external screenshot or something that only ever existed in a chat. The
good news is that the image was a picture OF data that this repository already owns, and the data is better
than a picture because it cannot go stale:

| what | where | what it holds |
|---|---|---|
| the LFO forms themselves | `core/include/akseq/play/lfo_forms.h` | the eight `LfoForm` value sequences - shape 0 is the bipolar form (steady state `{-32767, +32767}`), shape 2 the unipolar-positive one (`+8191, 0, +16383, 0, ...`), and so on |
| their test | `tests/lfo_forms.cpp` | what each form's sequence actually is, asserted rather than eyeballed |
| the FF7 modulator census | docs/10 section 10.4 | `0xB4`/`0xB5` vibrato and `0xB8`/`0xB9` tremolo, with event counts and the shape index that appears in the set |
| the FF4 modulator chart | docs/24 section 13 | the measured laws, polarity, cadence, delay, and the conversion losses |
| the cross-system schema | docs/32 | the canonical fields, so a future system's modulator has a place to be described |

**THE PROPOSED HOME IS THE SONG INFO TAB**, per the user, and the reason is the one they gave: someone
writing Final Fantasy music needs to see what modulator a song is using without reverse-engineering it. The
useful shape of that is a per-track list of the modulators the loaded song actually uses - kind (vibrato,
tremolo, pan LFO), rate, depth, delay, and SHAPE - which is exactly the set of fields docs/32 already
defines, so the tab would read the schema rather than invent its own vocabulary.

**DRAW IT FROM THE TABLE, DO NOT SHIP AN IMAGE.** The one design decision worth recording now: `lfo_forms.h`
is the authority for what each shape looks like, so the pane should render the shape from that table (the
values are already a sampled sequence) instead of embedding a picture that can silently disagree with the
code after the next edit. That also answers "the image is lost" permanently - it is reproducible.

**NOT IMPLEMENTED, by the user's own instruction** ("we're not going to implement that just yet"). This entry
exists so the material is findable and the decision is recorded; the two open-work items above (the visual
image, and the modulator stats) are the ones it would satisfy.

**THE IMAGES EXIST NOW, AND THEY ARE GENERATED, NOT DRAWN.** `python tools\make_modulator_reference.py`
writes both, so they are reproducible and cannot drift from the data they describe:

| image | shows |
|---|---|
| `docs/images/ff7-lfo-forms.png` | all 13 addressable FF7 shapes as step plots, parsed out of `lfo_forms.h`: each panel gives the shape index, the amplitudes, where the loop begins, the loop length and the mean. Labelled as AMPLITUDE profiles (the header's scale is 0x2000 = 1.0), because the SIGN a modulator gets is how a driver applies the form - which is why FF4's unipolar vibrato converts to shape 2 rather than shape 0. The footer names the shapes FF7's own songs use (vibrato 6, 1, 5, 0, 0x0A; tremolo 6, 0, 5, 0x0A). |
| `docs/images/ff4-modulators.png` | three panels. The vibrato is plotted from a REAL capture (15 Rydia.spc, `scratch/mesen_rydia.tsv`): the measured rising staircase sitting on the note's own pitch line, then the alternation, with the frame range, register range and the 10.39-cent swing. Tremolo and pan are labelled schematics of measured register behaviour (a multiplier that only ever attenuates; an added offset that takes both signs), and the panel footer carries the rate law, the delay in frames and the cadence. |

**Why the FF7 image is a step plot of amplitudes and not "the picture of the waveform":** the table holds
amplitudes, and the form's sign is decided by the driver that applies it. Drawing a signed wave from these
numbers would have been an invention - the first draft of the generator did exactly that and was corrected
before it shipped.

## 20. THE 2A03 IMPORT ASKS FOR LEGATO NOW - and the layout had been eating the first event of every imported track

**The user's request (2026-10-11):** *"all 2A03 imports should have legato (not slur) mode enabled if the
output driver supports it ... This will make the NES songs sound a bit more authentic."* Done, and the
reasoning is docs/39 §3.4: an AKAO note byte sounds for `delta - 2` unless slur or legato is on
(`akao_seq.cpp:276`), a NES note sounds its whole written span and re-attacks, and of the two switches that
suppress the cut **only legato keeps the re-attack** - measured on this driver by A/B in docs/10 §10.5.3
(legato off: same 455 key-ons, 330 more key-offs; slur off: 74 more key-ons). Slur was never the right
switch here; it was the cut's cost paid in the currency of the volume macros. `nes_to_akao.cpp` now opens
every non-empty track with `0xD0 LegatoOn` and closes it with `0xD1 LegatoOff` before the terminator, and
the application is gated on a new driver capability, `config::MusicSystemDriver::legatoMode` (true for
FF7's VERSION_1_0; false for the SNES AKAO V1 line, which `akao_snes_v1.cpp` records as having no slur or
legato command; false for VERSION_3_x, where the note carries its own length and there is no cut to
suppress). `NesTargetOptions::legatoMode` defaults to the running driver's own answer, so the alternative
the user floated - "import it and the driver could just ignore the commands" - is refused on evidence:
docs/10 §10.5.3's method note measured twelve slur bytes rewritten as `0xF3` turning 93 key-ons into 22.
A target without the command gets the old `0xCD SlurOff` and a tally entry naming the 2-tick cost.

**AND THE VERIFICATION FOUND SOMETHING BIGGER, WHICH IS WHY IT WAS WORTH DOING END TO END.** Exporting
FF1's Prelude and disassembling the PSF showed every track opening with `0xD0` **except the first one** -
and the pre-change binary did the same thing with the `0xCD` it used to write. The cause was in the shared
image-less layout, not in the NES codec: `layoutImageLessSequence` prepends
`FD TimeSignature` and `FE Measure` to the first track, and the inserted Measure declared **one** operand
where the format (and this project's own decoder table, `akao_seq.cpp`'s `kOpTable`) says **two**. Every
event after it was laid one byte early, so the decoder read the next event's opcode as the measure's high
operand. The disassembly said it plainly once the numbers were read rather than skimmed: `Measure measure
53249`, and 53249 is `0xD001` - the measure's own `01` with the swallowed `D0` beside it. The model still
contained the event, every count the export printed was unchanged, and only the BYTES lost it, which is
why it survived a green test suite: `tests/akao_encode.cpp`'s image-less layout test compared track counts
and note counts, never the opcode stream.

Fixed (`makeEvent(0xFE, "Measure", ..., 2u)`), and pinned so it cannot come back silently: that test now
compares the decoded first track's opcode stream against the model's, event for event, and asserts the
block's own bytes (`FD 30 04 FE 01 00 <the model's first event>`). A deliberately narrowed Measure fails it
on the event count and on the third opcode.

**THE EVIDENCE, all of it reproducible from this tree:**

| check | result |
|---|---|
| `ninja -C build-ui` | 90 targets, **zero warnings** |
| `ctest --test-dir build-ui` | **55/55 passed** (includes `gate_g2_akao_roundtrip`) |
| `akao_encode` (G2, fixture-free + 90 songs) | 38 checks passed; **90 songs byte-exact**; the new opcode-stream check passes |
| `nes_to_akao` | 92 checks, 0 failures (the legato path AND the no-legato fallback, the latter a hand-set `NesTargetOptions{false}`) |
| `driver_registry` | all checks passed (exactly one row claims `legatoMode`, and it is ff7) |
| `--nes-rom` + `--export-psf` + `psfinfo --disasm`, FF1 song 0 / FF2 song 18 / FF3 song 42 | every track opens `0xD0` at tick 0 and closes `0xD1`; **3/3/5 `D0`, 3/3/5 `D1`, ZERO `0xCC`/`0xCD`** |
| `tools\verify_checks.ps1` | selftest-ui, selftest-transport, selftest-edit, mml-click, ui-strings en/ja (45 of 45) all exit 0; `--mml-spans` FAILS with overlaps=1143 **in the pre-change binary too** - pre-existing, as AGENTS.md already records |
| `--selftest-reverb-bank` / `--selftest-snes-modal` | exit 0 with their real preconditions (`--rom FF4SNES\Final Fantasy IV (Japan).sfc`, `--snes-song 1 --replace-bank`); with a bare song they fail on "no ROM is open", identically in the pre-change binary |
| stray processes | 0 `akseq-qt` left running |

## 21. FF2 CHICOBO: THE TRACK NAMES WERE ALREADY RIGHT, AND THE LOOP PROBLEM IS THE PLAYER'S ONE WINDOW

**Two reports, one round (2026-10-11):** *"the instrument names in the track pane in the sequencer view were
not showing the NES instruments, they were showing the FF7 instruments ... the instrument list doesn't get
purged and replaced"*, and *"FF2 Chocobo has a problem with the sequence looping in track 2 and 3. Is it
misinterpreting a loop number in the mml? in our MML it only shows a ]1 so it only loops once, but I imagine
the NES version does loop more than once."*

### 21.1 The names: NOT REPRODUCED, and now pinned by a check that reproduces the ORDER

Every surface I could look at shows the NES bank's own voices, in both binaries, for FF1, FF2 and FF3:

| check | result |
|---|---|
| new `--nes-rom <rom> --selftest-nes-import` (loads FF7's Prelude, then re-imports the NES song through `openNesRomForCheck` — the FC/NES picker's own entry point) | song 3: `track 1 program=0 bank=pulse12 row=pulse12 PASS`, `track 2 program=16 bank=pulse25 row=pulse25 PASS`, `track 3 program=64 bank=triangle row=triangle PASS` |
| the same check swept over FF2 songs 0/3/4/18/19/30 and FF1 songs 0/3 | every row names the NES voice; no FF7 name anywhere |
| FF3 song 42 (five voices) | `pulse12`, `pulse25`, `triangle`, **`noise0`**, **`kick`** — the user's own rule, met |
| `AKSEQ_INSTRUMENT_LIST_DUMP=1` on the NES import | `instrument list: 128 row(s), names from the loaded bank`, first rows `000 pulse12`, `016 pulse25`, `039 pulse50`, `064 triangle`, `080 noise0`, `096 kick` — and the same in the packaged `dist\8Cetra\8Cetra.exe` |
| the pane itself, at full resolution (a downscaled read of the same screenshot first told me "Sine Wave Mid", which was WRONG) | `00 pulse12`, `01 pulse12` … `16 pulse25`: the bank's voices |

The requirement behind the report — *"those names are not hardcoded, they should be following the live
instrument that is playing in those tracks at all times"* — is implemented and was already: the row name is
the bank's `articulationNames[programMap[programAtPlayhead(track)]]` (`pushTrackInstrumentNames`,
`shell.cpp`), and `pushTrackInstrumentNames()` runs on every play tick (`shell.cpp:2254`), so a track
renames itself as its instrument changes.

**What is new is the reproduction of the ORDER.** Every NES check until now started a process with no song
loaded, which cannot see "the previous song's list was not replaced". `--selftest-nes-import` loads another
driver's song first and then the NES song, and compares the arrangement's own rows against the bank in use,
including the row COUNT (a 13-entry list left over from a 13-track song is exactly what "not purged" looks
like). It passes. If the user still sees FF7 names, the missing ingredient is the pane or the state, not the
code path this check drives — a screenshot from that session is what would settle it.

**The surfaces, enumerated rather than sampled.** Only two places in the shell can display a per-item
instrument name: the arrangement's track rows (`pushTrackInstrumentNames` → `ArrangementView`) and the
Instrument panel's list/Name field (`InstrumentPanel`, bank name first, model label as fallback). Both were
read at full resolution and both name the NES bank. Everything else that looks like it might — the
transport's instrument readout (`updateInstrumentReadout`, which prints "ch N   M notes"), the piano roll,
the effect rack — carries no instrument name at all. That is why the search ended here.

**What was NOT done.** The check has not been falsified by deliberately breaking the name path (making
`pushTrackInstrumentNames` ignore the bank) and watching it fail. That is the one piece of the discipline
missing for item 1, and it is recorded rather than glossed: the behaviour was verified five ways on the
shipped binaries, but "the check would catch it" is an argument from its construction, not a measurement.


### 21.2 The loop: the ROM says the DECODER is right and the PLAYER is the problem

`scratch/nes/ff2_song3_walk.py` walks FF2's own bank for one song and prints its control flow. **It must be
pointed at the same image the application decodes** — the first version read the Japanese NSF while the app
decoded the USA prototype, and the two have different tune tables, so it "proved" a 107-note Main Theme for
a song the app reads as 30 notes. Found by its own bank signature: `ff2.nes` bank `$0D` at file `0x34010`.

FF2 Chocobo (song 3) **in that ROM**, per channel:

| channel | one cycle | ends with |
|---|---|---|
| 0 (square 1) | 30 notes, 270 ticks | `$FE 9F9A` → `LOOPS FOREVER`, cycle at `$9F9A` |
| 1 (square 2) | **4 notes, 24 ticks** | `$FE 9FD4` → `LOOPS FOREVER` |
| 2 (triangle) | **6 notes, 36 ticks** | `$FE 9FE2` → `LOOPS FOREVER` |

The application's decoder reports **exactly** `30/270 4/24 6/36` (`AKSEQ_NES_TRACE=1`) — one cycle per
channel, with `loops_forever` for all three. So:

* **the `]1` is not a misinterpreting of a loop number.** `nes_to_akao` writes `0xC9 **operand 1**` for an
  unbounded NES cycle deliberately (docs/39 §6.3: one pass plus the loop point, the transport repeats it),
  and the MML prints that operand. The counted loops in the source (`$F8 2` and the `$FD` odd-pass break)
  are unrolled into the body by the walk, so their counts are in the music, not in the `]1`.
* **the decoding is right, and the defect is one window for all tracks.** The NES loops each channel
  INDEPENDENTLY, so Chocobo's channels repeat every 270, 24 and 36 ticks. The player takes ONE song-level
  window — `min(loopPoint)` to the end of the sequence (`player.cpp:457-511`) — and wraps the whole render
  at it, so tracks 1 and 2 hold their 24/36-tick cycle once per 270-tick window instead of running at their
  own rate. That is the user's "a problem with the sequence looping in track 2 and 3", audible.
* a second, smaller gap: the exported PSF carries `C9 1` per track, so a real driver plays the body once
  and falls through to `End`; only our own transport repeats it from `loopPoint`/`loopEnd`.

**The fix is per-track loop windows in the player** (and, for export, a per-track infinite encoding such as
an `0xEE` back-edge). That is not a one-line change: the render wraps a single frame range today
(`player.cpp:2445-2447`), and the timeline/cue model is built for one loop. It needs its own round with
rendered-audio verification, which is why it is written down here rather than rushed into this one.

**The one thing that WAS plainly wrong is fixed:** the tally sentence for an unbounded loop said *"became a
256-pass AKAO loop (0xC9 with operand 0)"* while the code writes operand **1**. The sentence is what a reader
consults when the MML says `]1`, so it now states what the bytes do. `nes_to_akao`: 92 checks, 0 failures;
`ninja -C build-ui` zero warnings; `ctest` 55/55.

### 21.3 The numbers the fix has to work from, now printed by the application

`AKSEQ_NES_TRACE=1` prints each FF2 channel's cycle and each landed track's window, so the next round does
not have to re-derive them from a script:

```
song 3 (Chocobo):  30/270(cycle@390,endless)  4/24(cycle@102,endless)  6/36(cycle@102,endless)
  hub track 1: window 12..endTick 780      hub track 2: 12..204      hub track 3: 12..204
song 4 (Main Theme): 57/1560(cycle@1560) 57/1560(cycle@1572) 125/780(cycle@1560)
  hub track 1: 48..3120    track 2: 72..3144    track 3: 48..3120
```

Two things follow, and they are the whole of the remaining work:

1. **The per-track windows are right; the player's single wrap is what is wrong.** Track 1's window is ~4x
   tracks 2 and 3's, which matches the decoder's own cycles (390 vs 102); the model is not the defect. What
   the player does with them is: `min(loopPoint)` .. end of sequence (`player.cpp:457-511`), one wrap for
   every track (`player.cpp:2445-2447`). So tracks 2/3 play their 192 ticks once per 768-tick window instead
   of four times at their own rate.
2. **The fix belongs in the landing, not in the renderer. IMPLEMENTED 2026-10-11** in `nes_to_akao.cpp`:
   after every track has landed, the codec collects the endless cycles (each track's `LoopStart` tick to
   its `LoopForever` tick), takes the **LCM** of their lengths as the song's shared window (capped at 16x
   the longest, so coprime cycles cannot ask for an unusable timeline — the cap is tallied), and writes each
   track's repeats into its `0xC9` operand. `0xC9 N` is exactly "the driver repeats the body N times", so
   the model, the player's expansion, the exported PSF, the notation and the MML all agree with the
   hardware, with **no change to the render path**. Verified on the real ROM:

   | song | cycles (master ticks) | `C9` operands before | after |
   |---|---|---|---|
   | FF2 song 3, Chocobo | 768 / 192 / 192 | 1 / 1 / 1 | **1 / 4 / 4** |
   | FF2 song 4, Main Theme | 3072 / 3072 / 3072 | 1 / 1 / 1 | 1 / 1 / 1 (unchanged) |

   The export says so in its own notes: *"the NES channels loop independently, so each endless track
   carries the repeats that fill the song's shared window (768 master ticks, the least common multiple of
   the cycle lengths): 2 track(s) repeat inside it"*. The MML for Chocobo's tracks 2 and 3 now reads `]4`
   instead of `]1` — the user's question answered in the text they were reading.
3. **Pinned by a test.** `tests/nes_to_akao.cpp`'s `sharedWindowTests` builds two endless tracks (768 and
   192 ticks) and asserts the operands are 1 and 4, the tally counts the filled track, the diagnostic names
   the window, and that a SINGLE endless track is left at one pass. The falsification is on the shipped
   path rather than in the abstract: the same export produced `count 1` on Chocobo's tracks 2/3 before this
   change and `count 4` after it. `nes_to_akao`: 98 checks, 0 failures; `ctest` 55/55; zero warnings.

## 22. THE ROWS CHANGED WHEN YOU PRESSED PLAY, AND THE DIVIDER WAS BEING REWRITTEN BY THREE HANDS

**Two reports, one root cause each, both found by looking rather than by reading a report** (2026-10-11).

### 22.1 Imported instrument names survived loading and died at playback

The user: *"I imported FF4's main theme, clicked replace and it did show the FF4 instrument manifest. Then it
hit play. And poof, it turned into FF7's."* Then: *"FF1's isn't working"* — and then, correctly taking back
their own assumption, *"my mistake"*: **both** were broken, identically.

`programAtPlayhead` asked the **Player** first whenever a transport existed (`soundingProgramOfTrack`), and
scanned the score's own `0xA1` only when there was no player. Those two are in different spaces:

| track | at load (score `0xA1`) | during playback (Player) | manifest for that number |
|---|---|---|---|
| FF4 Main Theme, track 4 | FF4 sample id **4** → `strings` | FF7 program **42** | FF7 catalogue: `Sine Wave Mid` |
| NES FF1, track 3 | NES channel program → `triangle` | wrong number → bank lookup misses | FF7 catalogue |

So every import's rows were named out of the FF7 catalogue the moment the transport ran, and the manifests
the imports bring - `FF4SNES/names.json` by sample id, the NES bank by its own program map - were missed
entirely. Loading had no player, which is why the first screenshot in this whole session looked clean.

**Fix:** the score's `0xA1` at the playhead wins; the Player is the fallback for a track whose `0xA1` has not
been reached yet. Verified with the transport running, in **both** binaries: FF4 replace = `strings` / `hsnare`
/ `phh` (352 programs resolved from the score, 0 from the player), mapped = `strings` / `snare` / `Chh`, FF1 =
`pulse25` / `pulse12` / `triangle`, FF3 song 42 = `pulse25` / `pulse25` / `triangle` / `noise4` / `kick`.
`AKSEQ_NAMES_TRACE=1` now prints each program's source permanently, because this defect was invisible in the
report that had been trusted: the report said `trackName ... name=phh` while the pane drew something else only
because the pane was **collapsed** (§22.2).

### 22.2 The divider had three writers, and the guard was on the wrong one

The user: *"your screenshots just proved another bug, that the application isn't persisting with the divider
settings"*, then *"the divider is too high so you can't see the track list"*. Both were true, and they are the
reason §22.1 could hide: with `dividerPercent=5` the arrangement is its header and no rows.

1. **No floor.** The rack had a pixel floor (74); the arrangement had none, and 5% of a 1600-px split is 80 px.
   Fixed with `kMinArrangementHeightPx = 132` in `settings.h`, enforced as the widget's minimum, against the
   stored percentage, and with the pane non-collapsible.
2. **The handlers were guarded, the writer was not.** Two rounds went into the `splitterMoved` handler
   (non-zero sizes, then a mouse-button gate). `AKSEQ_SPLIT_TRACE=1` then showed the handler recording *nothing*
   in the runs that kept resetting the file - because the writer was `saveViewSettings`, which re-derived the
   percentages from `verticalSplit_->sizes()` on every save. At exit the panes are mid-teardown, the clamp turns
   that into `kMinDividerPercent`, and out goes 5. It now writes `storedDividerPercent_` /
   `storedDividerPercentRack_` - the drag's numbers, loaded from the file and updated only while a handle is
   being dragged - falling back to the live sizes only when nothing was ever stored.

Verified: file set to `25/12`, then a FF4 `--play --rail 3` run, a plain run, and a NES `--play` run - the file
reads `25/12` after all three, where any one of them wrote `5/5` before. **Not verified:** that a real mouse
drag is written back; a drag cannot be driven headlessly, so that path is argued from the code and the user
dragging a handle and restarting is what closes it.

**The lesson worth keeping:** three times this round the fix was applied where the code *looked* wrong rather
than where the value was actually written, and each time the symptom came back with a new explanation. A trace
at the point of the write (`AKSEQ_SPLIT_TRACE`, `AKSEQ_NAMES_TRACE`) is what ended it - the reports were right
and the code reading was wrong.






## 43. FF123 MAPPING, REVERB AND PSF EXPORT - OPEN ITEMS (2026-10-11, late)

**(1) DONE** - the transpose column applies on Apply Mapping only, never on Replace Soundbank (af68f8).

**(2) CLOSED (2026-10-25) - the audition plays the row's chosen program with the song's own reverb (docs/80), and
the bypass state is re-pushed after every rebuild (UI-07, `bda15d0`).** Historical measurement below.
Measured in the packaged binary: output row 0 peak with reverb(2)=2863, with none=1638 ... after the STOP the
audio still to play is 247138 through the reverb (ring-outs=4) vs 1816 dry. InstrumentMappingDialog::stopPreview
calls the same Playback::stopAudition() the demo does, so the difference is state, not the call. Strongest
untested suspect: Playback::reverbBypassed_, which playAuditionFromBank folds in as
uditionReverb = reverbBypassed_ ? -1 : reverbType - with the transport's Reverb button bypassed the preview is
dry AND loses its tail, while the Songs tab still reads "Studio Medium" because that row compares only the header
preset. Fix if confirmed: let the MODAL audition the import's own reverb regardless of the app bypass. Second
suspect: Playback::load() clearing the audition when the import lands on Apply. Ask the user whether the
transport's Reverb button is lit in the failing session.

**(3) DIAGNOSED - the exported FF123 PSF is self-contained but may be NAMED .minipsf.**
**STATUS 2026-10-25: UNVERIFIED whether the extension rule shipped — re-measure before keeping this open.**
Tag evidence, same parser on both files: a stock FF7 file carries [TAG]utf8=1 / _lib=Final Fantasy 7.psflib,
the NES export carries [TAG]utf8=1 and NO _lib. That is BY DESIGN:
song_edit.cpp:684 forces the self-contained container whenever the sample bank is rewritten
(wantSelfContained = rewriteImage || extension == ".psf"), because an overlay that still names its .psflib
would have the library's own bank put back over the rewritten one. A self-contained container is correct; naming
it .minipsf is not, because a miniPSF by convention REQUIRES a _lib. The reference SPU player
(audacious-psf-psf2-spu-core) played the file anyway - AKAO detected, 98 key-ons, voices active from 0.19 s, 12 s
rendered - but only because the test folder held the psflib and AKSEQ_FF7PSF pointed at it.
NEXT: when the export rewrites the bank, either force the .psf extension or keep a _lib reference; then
verify by exporting WITHOUT any library in the folder and playing the result.

## 44. THE DESYNC COMPARISON - THE ORACLE IS UP, AND THE RECIPE THAT WORKS

The user: *"the psf output desyncs, when you finish that, please use mesen 2 mcp and psf spu mcp to compare
the outputs to see what's happening."* This is the hardware side, verified working on 2026-10-11 23:34.

LAUNCH (headless, self-terminating, no SmartScreen - the exe has no Zone.Identifier):

    pwsh -File tools/mesen_launch.ps1 -Rom "FF123NES\Final Fantasy III (Japan).nes" -TimeoutSeconds 180

It prints MCP READY and returns; the instance stops itself when the timeout expires, so nothing needs killing
(and nothing may be killed - rule 7). OBSERVED: {"pid":43416,"port":12345,"headless":true},
isible_windows=0.

MCP SCHEMA, as measured (newline-delimited JSON, one request per connection, 127.0.0.1:12345):

    {"method":"get_state","id":1}
      -> {"ok":true,"result":{"rom_loaded":true,"console_type":2,"mode":"free_running",
                              "frame_count":446,"pc":65349}}
    {"method":"read_memory","params":{"address":16405,"length":1},"id":2}   -> {"value":3}   ()
    {"method":"read_memory","params":{"address":"0x4002","length":2},"id":3} -> {"value":0}  (hex string is
                                                                             accepted but read as 0)

**USE DECIMAL ADDRESSES.** 4015 is decimal 16405 and answered 3 (channels enabled, the console is booted and
playing), while the string "0x4002" answered 0. console_type: 2 is NES. Do NOT call load_rom - it answers
ok:true and wedges the fork.

THE COMPARISON, next steps, in this order:

1. scratch/nes/apu_trace.py (to write): step the emulator frame by frame and read / (duty/length),
   / (period) and  per frame. A period write that CHANGES is a note-on; log frame -> (channel,
   period). Frames to seconds at 60.0988 Hz.
2. The same song's PSF trace from 	ools/psf_mcp_client.py --song <exported.psf> --all, which already carries
   register writes and voice snapshots with timestamps.
3. Align on the FIRST note-on and compare every later one as a cumulative error series. A CONSTANT offset names
   a tempo law (the export's own note: "one NES tick = 2 master ticks", docs/39 1); a GROWING error names tick
   rounding, and the frame where growth starts names the event that triggers it (a tempo write or a loop window -
   both are synthesised by the FF123 import).
4. Fix what the numbers name, re-export, re-compare to a stated tolerance.

DISCLOSURE CARRIED FORWARD: item 2 (the audition's reverb ring-out) is fixed by mechanism - key-off at the
cursor, resume behind the mixer's cursor (037353f) - but the user has not heard it and my own attempt to
capture the nonzero-cursor number failed three times (a truncated filter, then stdout while the check writes to
stderr, then an empty capture). The next round should run the packaged exe with AKSEQ_MAP_PREVIEW_DEMO and
AKSEQ_AUDITION_FLAG_CHECK and read stderr, not stdout.

### 44.1 THE SAMPLER WORKS; THE ORACLE MUST BE FRESH

scratch/nes/apu_trace.py reads the 2A03's four period registers per frame and reports a note-on when a
channel's period CHANGES, with frames converted at 60.0988 Hz. Two things were learned by running it:

1. **ONE CONNECTION FOR THE WHOLE TRACE.** The fork's listener answers the second hundred connections with
   WinError 10048 - Only one usage of each socket address is normally permitted, which killed the first
   version. The sampler now holds one socket open and pipelines newline-delimited requests down it. That is the
   shape to use for anything longer than a probe.
2. **A LONG-RUNNING CONSOLE IS THE WRONG SUBJECT.** Running against the instance that had been up for twelve
   minutes (frame 44,637) reported 0 note-on(s) on all four channels: the ROM is parked on a screen that is
   not playing the song. The MCP has no reset and load_rom wedges the fork (see 44), so the trace must be taken
   from a FRESHLY LAUNCHED instance - mesen_launch.ps1 with a timeout short enough that the sample lands inside
   the song - or the console must be driven with set_input to start one.

NEXT: relaunch, sample the first ~1200 frames (20 s) of FF1 or FF3, and pair that timeline with the same song's
PSF trace. The comparison itself is unchanged (44, steps 3-4): align on the first note-on, then read the
cumulative error - constant means a tempo law, growing means tick rounding.

### 44.2 A FRESH CONSOLE IS NOT ENOUGH - IT MUST BE PLAYING

Ran the diagnostic that separates "my sampler is wrong" from "there is no music": stepped a FRESHLY launched
FF1 (frame 2,674 onward, 700 frames ~12 s) reading the whole APU register file (\-\ and \,
decimal 16384-16403 and 16405) once per frame and counting every change.

    stepped 700 frames; registers that changed:
      NONE - the console writes no APU register in this window: it is not playing music

So the note-on rule is not what failed: **nothing is being written at all.** Both consoles tried so far were
parked on a silent screen - FF1's title screen has no music, and it stays silent until a game is started, which
is a long set_input sequence (new game, party creation) rather than one Start press.

NEXT, in order of least work:
1. Point the oracle at a ROM whose title/attract ALREADY plays music and sample the first ~1200 frames. The USA
   FF2 prototype and the Japanese FF3 are the candidates to try first.
2. If none does, drive set_input to reach gameplay and sample there - the trace does not care which song it is
   as long as the SAME song is exported for the PSF side.
3. Then pair the two timelines as 44.1 describes: align on the first note-on and read the cumulative error.

(The diagnostic itself is worth keeping: "which APU registers changed in this window" distinguishes a silent
console from a broken sampler in one run, and it is the first thing to do whenever the sampler reports zero.)

### 44.3 THE FF123 LOOP FILL IS WRONG BY CONSTRUCTION - THE "BREAKS APART" EVIDENCE

The user: *"the psf exports but the song breaks apart."* Read the export's own diagnostics and the exported
file's loop operands (FF2 song 3, "Chocobo Theme", psfinfo --disasm):

    layout note: the NES channels loop independently, so each endless track carries the repeats that fill the
                 song's shared window (768 master ticks, the least common multiple of the cycle lengths):
                 2 track(s) repeat inside it ...

    track 1  endTick 780   op C9 LoopUntil tick 780  count 1
    track 2  endTick 204   op C9 LoopUntil tick 204  count 4
    track 3  endTick 204   op C9 LoopUntil tick 204  count 4

**NO CYCLE DIVIDES THE WINDOW.** 204 x 4 = 816 and track 1's cycle is 780 - neither is 768, so the three loops
do not tile the window they were filled to. Track 1 is in fact LONGER than the window, so it is restarted 12
ticks early on every pass; tracks 2 and 3 run 48 ticks past it. The parts therefore do not line up on the second
pass, or the third, and that is precisely "the song breaks apart".

The same export states its own contract: the window is "the least common multiple of the cycle lengths" and is
capped at 16x (docs/39 6.3, 
es_to_akao.cpp's shared-window fill). LCM(204, 780) is 13260, so the cap engaged -
which is the capped tally branch whose own sentence is "the endless cycles share no small common window, so
every track was left with one pass and the transport loops the longest one". That sentence describes a DIFFERENT
fallback from what the file contains: the file has count 4 and count 1, not one pass each.

NEXT, and the numbers name the fix: the fill must either use a window every cycle divides (the true LCM, or each
cycle's own multiple) or, when the cap makes that impossible, say so per track and emit ONE pass for every track -
never a window some cycle cannot tile. FF1 song 0 is the control: window 3456, "1 track(s) repeat inside it",
which is the well-behaved case (its own extra note is the re-grid: 2353 events, worst 6 ticks).

### 44.4 THE FILL TRUSTS cycle.length, AND TRACK 1 PLAYS 12 TICKS LONGER

Round 9 tried the capped-branch fix first, and the build proved it was the WRONG BRANCH for this song - worth
recording because it narrows the cause to a specific number.

FF2 Chocobo exports window = 768 master ticks and 768 = 4 x 192, so tracks 2 and 3 (cycles 192) TILE it
exactly; the cap never engaged for them and my change to the capped path could not alter the file (it did not -
byte-identical counts). What is wrong is TRACK 1:

    track 1  endTick 780   op C9 LoopUntil tick 780  count 1
    track 2  endTick 204   op C9 LoopUntil tick 204  count 4
    track 3  endTick 204   op C9 LoopUntil tick 204  count 4

Track 1's written body is **780** ticks while the window the fill used is **768** - a 12-tick disagreement between
EndlessCycle::length (768, per the code's own comment "its three channels cycle at 768, 192 and 192 master
ticks") and the track's actual endTick (780). So the fill fills against a window the longest track does not
respect: track 1 loops at 780, tracks 2/3 at 4 x 192 = 768, and the parts are 12 ticks apart on the second pass -
"the song breaks apart".

NEXT: find where EndlessCycle::length and the emitted ndTick diverge (12 ticks, one NES tick = 2 master
ticks, so 6 NES ticks: a length-table row, a tie, or the last note's span not being counted). Assert in a test
that every endless cycle's length EQUALS its track's endTick, which the current code cannot satisfy for this song.
The defensive change from round 9 stays: a count is only written when the window divides the cycle exactly and
fits the driver's 8-bit operand, otherwise one pass - that is what the code's comment already promised.

### 44.5 THE 12 TICKS ARE AN INTRO BEFORE THE LOOP POINT

EndlessCycle::length is documented at its definition as "master ticks, LoopStart to the close" - measured FROM
the LoopStart. Track::endTick is measured from tick 0. FF2 Chocobo track 1 fits those two facts exactly one
way:

    endTick 780 - cycle.length 768 = 12 master ticks (6 NES ticks) of INTRO before its LoopStart

So the fill solves count x body = window while the track actually plays intro + count x body. No integer
count can tile the window when there is an intro, and the exported track 1 (count 1) does not line up with
tracks 2/3 (count 4 of a body that has no intro) - the parts are 12 ticks apart on the second pass. That is
"the song breaks apart", and it is not a rounding error or a tempo law: it is a structural mismatch between what
the fill measures and what the driver plays.

THE EDIT THIS NAMES, for the next round (three lines, but they touch the cycle collection so read it first):

1. EndlessCycle gains the intro: std::int32_t intro = 0; set where the cycle is pushed (the LoopStart's tick,
   from the same walk that knows it).
2. The fill requires intro == 0 for every cycle - alongside the round-9 guard that the window divides the body
   exactly - and otherwise falls to ONE PASS for all tracks, which is the fallback the comment already promises.
3. A test asserts intro + count x body == window for every endless track, which the current code cannot satisfy
   for this song, and asserts that a song with no intros (FF1 song 0, the control) still fills.

UNTIL THEN the symptom is understood but not fixed: a song whose channels start at different points before their
loop has no single-window representation, and the honest output for it is one pass per track rather than a
12-tick drift.

### 44.6 THE PULSE DELAY AND THE MISSING VOLUME EXPRESSION, MEASURED (FF2 CHOOBOO EXPORT)

The user, after the loop fix: *"well it's certainly not fixed yet. The triangle plays properly, but the pulses go
out of sync because of some delay. Their reverb do not play in the PSF, and the volume expression isn't playing
either."* Three symptoms, one channel. The PSF-SPU MCP on the exported f2s3.psf (self-contained, no library:

    akao=True  writes=825  seconds=12.0
    register totals: VOLL 95, VOLR 95, PITCH 71, KEYON_LO 36, ADSR1 33, ADSR2 30
    voice 0  first_active=0.1595 s   nonzero_envelope=245   pitch_writes=31
    voice 2  first_active=0.2429 s   nonzero_envelope=628   pitch_writes=14
    voice 1  first_active=0.4620 s   nonzero_envelope= 18   pitch_writes= 5

**Voice 1 is the outlier by every measure**: it starts 0.30 s after voice 0, and it has 18 envelope snapshots
against 245 and 628 - a channel with almost no volume movement. That is "the pulses go out of sync because of
some delay" and "the volume expression isn't playing", in numbers. The triangle (the voice with the most envelope
activity) is the one the user says plays properly.

NEXT PROBES, in this order (each is one MCP call):
1. Which TRACK each voice belongs to: compare the export's per-track ProgramChange operands with the voices that
   light up, so "voice 1" can be named as pulse 1, pulse 2 or the triangle rather than guessed.
2. Whether the late voice carries the volume events at all: count that track's 0xA3 Volume / 0xA8 Expression
   events in psfinfo --disasm against the triangle's. The 0.30 s delay and the absent expression may be the
   same defect - a channel whose control events were dropped or attributed to another track.
3. The reverb claim, which the register totals cannot answer: the SPU's reverb configuration is NOT in the voice
   register mirror, so "their reverb does not play" needs the reverb registers (delay/depth/feedback) read
   directly, or the audible tail measured after a note stops on each voice.

### 44.7 WHY IT PLAYS IN THE SEQUENCER BUT NOT IN THE EXPORT

The user: *"this is turning to be a larger PSF export failure for FF123's imported driver (what I don't
understand, is if it plays in our sequencer, why doesn't it play when exported?)"* The answer is structural, and
the measurements below say which half of it is at fault.

**Our sequencer plays the MODEL with OUR Player. The export plays the same events re-encoded as AKAO bytes,
executed by the FF7 DRIVER in the psflib.** Our Player implements the semantics we intended; the driver has its
own. So a defect that appears only after export is either something our encoder dropped, or something the
driver requires that our events do not say - never something wrong with the model, which is why it sounds right
in the sequencer.

Per-track control events in the EXPORTED ff2s3.psf (psfinfo --disasm, counted by opcode):

    track 1: Volume=150  Expression=0  Fade=0  Program=1  Legato=1  ReverbOn=1  Tempo=1
    track 2: Volume= 13  Expression=0  Fade=0  Program=1  Legato=1  ReverbOn=1  Tempo=0
    track 3: Volume=  0  Expression=0  Fade=0  Program=1  Legato=1  ReverbOn=1  Tempo=0

THE DATA IS THERE. The volume macros ARE in the file - 150 events on the busiest track - and ReverbOn is written
on every track. So nothing was dropped by the encoder. What is missing is what the DRIVER needs:

1. **0xA8 Expression is never written, on any track.** The driver scales a voice by its expression; our Player
   does not. The SNES path learned this already: kao_snes_v1.cpp emits A8 Expression for FF4's volume sets
   (its case 0xF2). The FF123 import writes 0xA3 Volume per note and no expression at all, so the pulses'
   volume behaves differently in the driver than in our Player - "the volume expression isn't playing".
2. **0xEA ReverbDepth is never written.** 0xC2 ReverbOn lets a track into the reverb; the depth is what
   decides how much of it feeds the effect. A voice at depth 0 is switched on and inaudible in the effect -
   "their reverb do not play", while the triangle, which the user says sounds right, is the one with no volume
   events of its own to mask it.
3. **The delay correlates with the volume-event count.** Track 1 carries 150 volume events and starts 0.30 s
   after voice 0 (44.6); the triangle carries ZERO and is the track reported as playing properly. If the driver
   charges a tick per control event, the busiest track is pushed behind the others by exactly this effect - so
   the third symptom and the first are plausibly one defect, and the fix is to stop stamping a volume event per
   note where the driver charges for it (or to batch them).

NEXT, in this order: check whether the FF7 driver's own files carry 0xA8/0xEA at all (a stock FF7 PSF is the
control), then emit 0xA8 Expression with the FF123 import's per-note volume and 0xEA ReverbDepth on every
track, then re-measure the three voices with the SPU MCP (44.6) - first_active times should converge and the
pulse channel's envelope activity should stop being an outlier.

### 44.8 THE CONTROL: THE DRIVER'S OWN FILE USES A8 AND EA, AND SETS VOLUME ONCE PER TRACK

The FF123 export and the driver's own vocabulary, side by side. The control is the host every export borrows,
FF7PSF/101 The Prelude.minipsf, disassembled the same way:

    stock FF7 file, per track:  Volume=1  ReverbOn=1  Expression=1..6  ReverbDepth=0..1
      ReverbDepth operands seen: depth 10240
      Expression operands seen:  value 33, 41, 16, 41, 33, 66 ...

    our FF123 export:           Volume=150 (track 1), 13 (track 2), 0 (track 3)
                                Expression=0 on every track
                                ReverbDepth=0 on every track

THREE DIFFERENCES, AND EACH ONE IS A SYMPTOM THE USER REPORTED:

1. **Volume is set ONCE per track by the driver's own files; we stamp it per note** - 150 times on the busiest
   track. If the driver charges time for each control event, that is the pulse delay (voice 1 starting 0.30 s
   after voice 0, 44.6) - and it explains why the triangle, which carries ZERO volume events, is the track the
   user reports playing properly. The FF123 import's per-note volume macro belongs in 0xA8 Expression /
   0xA9 ExpressionFade, which is what the driver bends over time, not in 0xA3.
2. **0xA8 Expression is used by the driver's own files on most tracks and never by us.** The driver scales a
   voice by its expression; our Player does not, so the pulses' level is at the driver's default instead of what
   the model says - "the volume expression isn't playing".
3. **0xEA ReverbDepth is a real opcode with a WORD operand** (depth 10240 in the stock file) and we never
   write it. 0xC2 ReverbOn only lets a track into the reverb; the depth is what feeds it. Depth zero means the
   track is switched on and contributes nothing - "their reverb do not play".

NEXT (all three in one change, then one measurement): emit 0xEA ReverbDepth with the driver's own kind of value
on every track that has reverb on; emit 0xA8 Expression for the FF123 per-note volume instead of stamping
0xA3 per note, keeping 0xA3 once per track as the driver's files do; then re-run 44.6's per-voice measurement
and require the three first_active times to converge and the pulse channel's envelope activity to stop being an
outlier. The FF4 path already writes A8/A9 for its volume sets (kao_snes_v1.cpp case 0xF2), so the shape
of the emission exists in this codebase to copy.

### 44.9 THE A8 CONVERSION IS REFUTED BY MEASUREMENT, AND PUT BACK

Converted the per-note 0xA3 Volume to 0xA8 Expression (the vocabulary the driver's own files use, 44.8) and
measured it. The file came out exactly as intended - Expression=150 / 13 / 0 and Volume=0 per track, beside
the new ReverbDepth - and **the SPU trace did not move**:

    before (A3 per note):  voice 0 0.1595 s, voice 2 0.2429 s, voice 1 0.4620 s
    after  (A8 per note):  voice 0 0.1595 s, voice 2 0.2429 s, voice 1 0.4620 s
    register writes 1212 in both

So the pulse delay is NOT the A3-versus-A8 choice. That hypothesis is dead, and it was worth one export to kill
it. Three pinned assertions also failed with the change (the FF1 envelope path expects opcode 163 = A3; the
conversion emits 168 = A8), so the change is reverted and the tree is green again (159 checks, 0 failures).

WHAT THIS LEAVES, for the next round, in order:
1. The delay is not the opcode. Measure WHERE the late voice's notes are: irst_active=0.4620 s for voice 1
   with 5 pitch writes against 31 and 14 - so the track starts late AND has little of its own. Read the exported
   sequence's per-track first NOTE tick (not the first control event) and compare it with the model's own first
   note tick for that track: if the file's is later, the encoder moved it; if the model's is late too, FF2's
   pulse 2 genuinely rests there and the user's "out of sync" is about something after the start.
2. The A8 change is still the right vocabulary for "the volume expression isn't playing" - it just is not the
   delay fix. Land it together with the three test expectations updated (163 -> 168) and a measurement before and
   after, so the change and its evidence travel together.
3. ReverbDepth is in and verified (f2d886b); the ear is the judge of whether the pulses now sound wet.

### 44.10 THE ENCODER IS FAITHFUL AT THE START - THE LATE PULSE IS THE SOURCE'S OWN REST

The probe 44.9 asked for: compare what the model says it has with what the file contains, per track. FF2 song 3,
the shell's own line versus psfinfo --disasm:

    model:  tracks (notes/ties/rests/endTick): 0:30/3/17/780  1:4/0/9/204  2:6/0/9/204

    file:   track 1  notes 30  firstNoteTick 0    lastNoteTick 776   (endTick 780)
            track 2  notes  4  firstNoteTick 36   lastNoteTick 180   (endTick 204)
            track 3  notes  6  firstNoteTick 12   lastNoteTick 180   (endTick 204)

EVERY NOTE COUNT MATCHES EXACTLY. Nothing was dropped, duplicated or moved by the encoder, and track 2 (a pulse)
GENUINELY begins at tick 36 - the source's own rest, not an export artifact. At this tempo tick 36 lands right
where the SPU trace saw that voice arrive (irst_active=0.4620 s, 44.6), so the two measurements agree about the
cause and neither is a defect.

WHAT THIS MEANS FOR THE USER'S "OUT OF SYNC": the entry is faithful, so either the original really does enter that
way (and the sequencer's playback sounds the same as the export at the start), or the drift they hear happens
LATER than the first note. That makes the remaining question a per-note alignment over several seconds, not a
start offset - which is exactly what the two-oracle comparison was asked to answer, and the hardware side of it
still needs a console that is actually playing (44.2: FF1's title is silent, so try the USA FF2 prototype or the
Japanese FF3, whose titles are the candidates).

NEXT PROBE, concrete: run the APU sampler (scratch/nes/apu_trace.py) against a console that is playing, take the
psf-side trace of the same song, align on the FIRST note of each channel and print the per-note error series for
ten seconds. A flat series means the export matches the hardware and the "desync" is the source's own phrasing; a
ramp means a tempo/tick law, and the frame where it starts names the event.

### 44.11 THE HARDWARE TRACE IS BLOCKED ON INPUT, AND WHAT THAT LEAVES ANSWERABLE

Tried all three fixtures with the silent-console test first (400 frames each, the whole APU register file, every
change counted):

    FF1 (USA)            changes: NONE
    FF2 (USA prototype)  changes: NONE
    FF3 (Japan)          changes: NONE

So every title screen in the fixture set is silent and the console has to be DRIVEN into the game before any
music exists. The MCP has set_input, but its parameter schema is not documented in the launcher (the same gap
that made step_frame a guess, 44), and reaching gameplay in these games is a new-game flow - names, classes,
party - not one Start press. That is the blocker, and it is a blocker on AUTOMATION, not on the sampler: the
sampler itself is proven (it steps frames, reads the registers over one pipelined connection and writes a JSON
trace).

WHAT REMAINS ANSWERABLE WITHOUT THE HARDWARE, and it is most of the question. The two-oracle comparison was
asked for to find whether the *export* drifts. That can be split:

  * ENCODER FIDELITY - does the file contain the model's notes, at the model's ticks? 44.10 answers the counts
    and the first ticks per track (30/4/6 exactly, first notes at 0/36/12). Extending it to the FULL per-note
    series for ten seconds is the same comparison at more points and needs no emulator - only a per-note dump of
    the model, which the shell does not print today.
  * DRIVER SEMANTICS - does the driver SOUND those notes the way our Player does? That is where 44.6-44.8 already
    produced evidence: ReverbDepth missing (fixed), Expression missing (attempted, refuted as the delay
    cause), Volume stamped per note where the driver's own files set it once.

So the next useful step is NOT another emulator launch: it is a per-note dump of the model beside the file's
per-note dump, per track. If those agree, the export is faithful and everything the user hears differently is
driver semantics - which is measurable with the SPU MCP alone, and the emulator becomes optional rather than
blocking.

## 45. THE VERIFICATION BAR, WITH THE INVOCATION EACH CHECK NEEDS

Round 7's AGENTS rule is that every --selftest-* flag exits 0, but the flags are not interchangeable and the
messages they print when misused read like code failures. This is the recipe that works, established the slow way
over three rounds (a silent process, two wrong hypotheses, and two different path/env traps).

    # the two that need nothing
    dist\8Cetra\8Cetra.exe --selftest-dividers --exit-after 20000      -> dividers self-test: PASS
    dist\8Cetra\8Cetra.exe --selftest-ui       --exit-after 20000      -> ui self-test: PASS

    # the four that need a song or a ROM on the command line
    --selftest-nes-import  --nes-rom "<rom>"  --nes-song 3
    --selftest-edit        "<song.minipsf>"
    --selftest-snes-modal  --rom "<rom.sfc>"
    --selftest-transport   "<song.minipsf>"

    # ...and the one that also needs the bank import flag it names
    --selftest-reverb-bank --rom "<rom.sfc>" --snes-song 13 --replace-bank

**UPDATED 2026-10-25:** the build tree now carries its own Qt runtime (`akseq_deploy_qt_runtime` POST_BUILD,
docs/57), so the build-tree exe starts without `devshell.ps1`; source it for `cl`/`cmake`/`ninja`. The
`-1073741515 / 0xC0000135` signature only appears in a fresh tree before its first shell build. (The paragraph
below is the historical state.)

ALL OF THOSE NEED . tools\devshell.ps1 FIRST if the exe is the BUILD TREE's. Without the Qt environment it does
not start at all: no output, no verdict, and Start-Process's ExitCode is **-1073741515 = 0xC0000135 =
STATUS_DLL_NOT_FOUND**. That signature cost three rounds of reading silence as a code problem. --ui-strings
kept answering throughout because it runs from the PACKAGED copy, which ships its own DLLs, and because it exits
before the window is created.

AND QUOTE THE PATHS. Start-Process -ArgumentList @('--nes-rom', ) joins with spaces, so a path containing
one is split and the app reports ROM not found or unreadable: ...\Final. The Mesen launcher documents the same
trap for its own ROM argument; it applies to this binary too. Either quote it (" +  + "") or run the exe
with the call operator &, which quotes for you.

VERIFIED 2026-10-11, all green: ctest 55/55; --ui-strings 54/54 in en and ja; dividers PASS; ui PASS;
nes-import PASS (tracks 40/77/104, "every row names the bank in use"); edit PASS (delete/undo/redo/transpose);
snes-modal PASS (mapping latch, target catalogue); transport exit 0 (	imelineOrigin arrangement=236
pianoRoll=236 aligned=PASS); reverb-bank PASS on songs 13, 1 and 2.

### 44.12 THE "DELAY" WAS MY MEASUREMENT, NOT THE EXPORT - A CORRECTION

Read every note onset in the exported file, per track, with the tempo operand (FF2 song 3):

    tempo operand in the file: 30100
    track 1: 30 notes  first=0   last=776  gaps 4/24/84   monotonic  withinEndTick  beat offsets: 5 distinct
    track 2:  4 notes  first=36  last=180  gaps 48/48/48  monotonic  withinEndTick  beat offsets: ALL 36
    track 3:  6 notes  first=12  last=180  gaps 24/24/48  monotonic  withinEndTick  beat offsets: 12 or 36

EVERY TRACK IS BEAT-LOCKED AND MONOTONIC. Track 2 - the pulse I called "late" in 44.6 - has onsets exactly 48
ticks apart, every one at tick % 48 == 36: a pulse entering on the last quaver of each bar, which is what the
source writes (44.10 showed the same first tick of 36 in the model). There is no delay, no drift and no
accumulation in the file's timing.

**SO THE "0.30 s DELAY" I REPORTED WAS AN ARTEFACT OF MY OWN MEASUREMENT.** 44.6 compared
irst_active_seconds from the SPU trace - which is the first NONZERO ENVELOPE snapshot, i.e. where the
driver's ATTACK becomes audible - against another voice's, and read the difference as a note arriving late. It is
not: it is the note's tick (36) plus that voice's own attack. The right comparison is note onset to note onset,
and this is it. That correction matters because two rounds were spent treating a defect that does not exist.

WHAT IS LEFT OF ITEM 4, honestly: the file's TIMING is faithful (onsets, counts and loop windows all match the
model), and the file's TOOLKIT is now complete for reverb (ReverbDepth, fixed). The one remaining difference the
driver's own control exposed is 0xA8 Expression (44.8) - the per-note volume macro living in 0xA3 Volume where
the driver's files use A8 - which is about ARTICULATION and LEVEL, not time, and which was attempted and
reverted once (44.9) because it broke three pinned assertions and had to travel with them.

NEXT: land the A8 change WITH its three updated expectations and a before/after measurement of the per-voice
envelope activity (not irst_active, which is what misled me - use 
onzero_envelope_snapshots for the same
voice before and after). If the user then still hears the pulses as "out of sync", the remaining candidate is
that the two pulse tracks share an articulation in the driver's voice allocation, which is a different
investigation and needs the export's per-voice program map printed beside it.

### 44.13 set_input's SCHEMA, FOUND BY PROBING - AND THE TITLE STILL WANTS MORE

The launcher does not document set_input (the same gap that made step_frame a guess). Probed it directly and
the fork answered on the eighth try:

    {"method":"set_input"}                                    -> {"ok":true,"result":{"port":0,"buttons":0}}
    {"method":"set_input","params":{"buttons":8}}             -> {"ok":true,"result":{"port":0,"buttons":8}}
    {"method":"set_input","params":{"buttons":["start"]}}     -> {"ok":true,"result":{"port":0,"buttons":0}}   (ignored)
    {"method":"set_input","params":{"button":8,"player":1}}   -> {"ok":true,"result":{"port":0,"buttons":0}}   (ignored)

**{"buttons": <bitmask>} is the shape**, it echoes the applied state back (so a mis-typed key is visible rather
than silent), and unknown keys are ignored rather than refused. NES Start is bit 3 = 8 in the standard controller
byte, which is what was sent.

IT WAS NOT ENOUGH FOR FF3. Five Start presses over ~200 frames registered on every call (the echo said so, and
the frame counter advanced to 21,684) and the next 1,500 frames still produced **0 note-ons on all four channels**.
Two candidates, and the next round can separate them in one run:
  * FF3's title flow needs more presses (title -> menu -> new game -> ...), not five; or
  * the bit mapping is Mesen's button INDEX rather than a bitmask (A=0 B=1 Select=2 Start=3), in which case the
    value to send is 3, not 8.

DISCRIMINATING TEST: sweep the bits one at a time - send 1,2,4,8,16,32,64,128 for a few frames each while
watching \ and the period registers after every step - and see which value makes the console respond. That
is one script and no guessing, and it also settles whether set_input latches for one frame or sticks.

STATE OF THE HARDWARE TRACE: still blocked, on input rather than on the sampler (which is proven). Rounds 17 and
26 are the two rounds against this same concrete obstruction; the policy wants three before calling the GOAL
blocked, and the bit-sweep above is a real next step rather than another retry.

### 44.14 THE HARDWARE TRACE IS BLOCKED PERMANENTLY-ISH: set_input HAS NO EFFECT IN THIS BUILD

The bit sweep (44.13's next step) ran on a fresh FF1: twelve candidate values - the bitmask reading of every
button (1,2,4,8,16,32,64,128) and the INDEX reading of A, B, Select and Start (0,1,2,3) - each held 5 frames,
released, then 45 frames to let the game react, comparing the whole APU register file before and after.

    every one of them: registers changed: none

So it is not the value and not the timing: `set_input` returns `ok:true` with the state echoed back and changes
nothing the console can see. The likely reason is what this build IS - `mesen_launch.ps1` starts it as
`--testRunner --timeout=N <rom>`, a scripted test runner, whose input very likely comes from a script or movie
file rather than from the MCP. That is a property of the tool, not a defect to fix here.

THREE ROUNDS, SAME OBSTRUCTION (17, 26, 27), now named: the console cannot be driven to gameplay, and all three
titles are silent indefinitely (60 s of FF3 sampled with zero APU writes), so the 2A03's own note-on timeline
cannot be captured. The hardware half of the two-oracle comparison is therefore out of reach with this build.

IT DOES NOT BLOCK THE OBJECTIVE, which is why the goal is not being called blocked. What the comparison was FOR
has been answered without it: 44.12 measured the exported file's onsets as monotonic, inside their endTick and
beat-locked, and 44.10 showed the note counts and first ticks match the model exactly. The three differences the
driver's own file exposed (44.8) are all addressed - ReverbDepth written, A8 Expression written, Volume no longer
stamped per note - and the verification bar is green (45).


### 44.16 THE VOLUME THAT NEVER PLAYED: THE ATTACK CANCELLED THE DECAY, AND THE TRACE FIELDS THAT MISLED ME

Localised by a subagent measurement, then fixed here. The user's symptoms were "the sequence is not syncing up" and
"the volume is not playing".

TIMING IS FAITHFUL, measured two ways: the model's 30 melody notes match PSF voice 0's 30 key-ons one for one with
a fit of t = 0.008578 * tick + 0.135 (max residual 8.6 ms over all 30), and every track's onsets are monotonic,
inside its endTick and beat-locked (44.12).

THE VOLUME DEFECT, in the exported stream itself. On the tick a note starts, our stream carried the previous
note's decay tail and then the attack level, ONE EVENT LATER:

    A9 tick 4  length 4  target 118      the tail
    A9 tick 4  length 1  target 127      the attack

so the level is back at maximum before the decay can sound. The driver's envelope therefore never leaves full
scale - the SPU trace's ENVX is only ever 32767 - and the model's 17.4 dB per-note sweep renders as +2.1 dB. The
stock file never emits that pair: its fades are HELD (A9 length 96 target 41, length 144 target 16).

THE FIX (7f3a674): rewrite each tick's Expression/ExpressionFade events in place, DESCENDING by target, so the
attack precedes the decay. In place matters - the first attempt DELETED the cancelled events, which shifted every
offset, broke 19 index-pinned assertions and barely moved the audio (rms 1675.1 -> 1648.6). In-place keeps the
count and every offset, the tests do not move, and the stream becomes attack-then-decay like the driver's own.

  before: A9 tick 4 length 4 target 118 | A9 tick 4 length 1 target 127
  after:  A9 tick 4 length 1 target 127 | A9 tick 4 length 4 target 118

Measured after, with each note's window mapped by the law above: the model's FALLING notes now fall in the render
(last-third/first-third rms 0.27, 0.29, 0.43, 0.67 where they were flat or rising) and its flat notes stay flat
(1.12). Windows that overlap the other two tracks are contaminated by them - a limit of this measurement, not of
the file; rendering one track alone finishes it.

TWO TRACE FIELDS THAT MISLED ME, for the record, because both cost rounds:
  * `first_active_seconds` is where the driver's ATTACK becomes audible, not where a note starts (44.12);
  * `c.masterL/masterR` is the MAINVOL REGISTER, not audio - it holds two values over 720 frames and its "65343"
    is 0xFF3F. The saturation I reported from it was an artifact, and the STOCK file shows the identical value.
    Real audio comes from `build-ui\tools\psfinfo.exe --render <psf> <out.wav> <seconds>`, and the model's own
    event list from `--nes-notes <file>`. Both are the tools this measurement needed and neither was used until
    it was asked for three times.

SHARED-TREE DISCLOSURE: commit 7f3a674 staged core/src/codec/nes/nes_to_akao.cpp while another writer was editing
it, so it also contains that writer's in-flight vibrato emission (kOpVibrato/kOpVibratoDepth/kOpVibratoOff,
VibratoShape currentVibrato, the closeMode lambda). It was not silent by intent - the file cannot be staged in
pieces by path - but it is a rule 9 sweep and it is recorded here. Their code compiled once they repaired their
own controlEvent call, which the package build caught after a targeted ninja had reported clean: build the WHOLE
tree, not named targets, before believing it is green.


### 44.17 Open Item: Investigate FF7 AKAO Vibrato Rate/Speed in PSF Exporter

**ANSWERED 2026-10-18:** the FF7 rate law is `f = 6.53 ± 0.02 / code` Hz, measured through the headless PSX rig
(docs/32); the old `6.25/code` was near-right and the 34× vibrato error was the FF4→FF7 operand copy. Confirm
`player.cpp`'s `lfoRateHzForCode` against docs/32 before re-opening.

**Flagged by the user (2026-10-12):** *"the vibrato speed plays incorrectly in the PSF exporter so we'll have to flag that we need to investigate that our FF7 Akao values might not be correct."*

**The core question to investigate:**
In exported PSF files, the vibrato oscillation speed / rate sounds incorrect when played back through the PSX sound driver and SPU emulator.

**Items to check and verify:**
1. **The FF7 driver's own LFO rate implementation**:
   - Inspect driver routine `0x8002ED74` (which handles the rate operand from opcode `0xB4` at offset `120($s0)`).
   - Our player currently assumes `f = 6.25 / code` (or measured `6.53 / code` Hz). We need to verify whether the MIPS driver decrements by `code` per SPU frame (240 Hz), or whether it indexes an internal table, or whether the rate operand has a different scaling factor.
2. **PSF SPU MCP measurement**:
   - Use `tools/psf_mcp_client.py` (`register_writes` with `reg="PITCH"`) on exported PSFs across various `0xB4` rate codes (1, 2, 3, etc.) to extract the exact timestamps of pitch peaks and zero-crossings directly from the emulator.
   - Measure the actual hardware oscillation period (in milliseconds and Hz) produced by the PSX driver for each code.
3. **Reconcile our importer emission and player model**:
   - Once the true rate law of the FF7 driver is pinned down from the MIPS disassembly and SPU pitch writes, update the rate conversion functions in `core/src/codec/snes/akao_snes_v1.cpp` (`ff7VibratoCodeForFf4Rate`), `core/src/codec/nes/nes_to_akao.cpp`, and `core/src/play/player.cpp`.
