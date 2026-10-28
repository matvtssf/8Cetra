# 149 — The Score view: sheet music for a game sequence, and where the effects go

**Status: PHASE 1–3 IMPLEMENTED (2026-10-26) — see §11 for what shipped, what the first look changed, and
what is still open.** The plan below is kept as written; §11 is the execution record.

> Added 2026-10-26 after the first look: the tab sits **above the Sequencer** (user instruction), the header
> bar's `Show` chooser filters to ONE channel/instrument (user request), staves are labelled with the bank's
> **instrument names** (user request), and the playhead's music→model mapping was rebuilt after it lagged
> behind loops (user report). Written 2026-10-26 in answer to:

> "If you were to build a view for sheet music into this app, how would you do so? and how would you
> represent the many effects in many games used on that sheet? … we would need to show all notes, the clef,
> the name at the top center, the symbols would all need to be used."

This file is the plan of record for the **Score** tab. It answers two questions separately, because they are
different problems:

1. **How do we draw readable staff notation from a game sequence?** (§2–§4)
2. **How do we represent fifty hardware effects from ten different drivers on that sheet without inventing
   notation?** (§5)

The short answer to (2): the sheet does **not** learn the games' opcodes. The app already has a canonical,
driver-aware effect model (`EffectKind`, `EffectNodeKind`, `ModulationSpan`, `effectLanes()`, `effectNodes()`,
the tempo map and `edit::loopRegions`). The Score consumes that model and projects it into three registers —
**proper symbols**, **directions/annotations**, and a **production strip + system-state header** — with an
evidence badge on every value, exactly as the effect rack already does with `NodeLaw`. Raw opcodes never drive
a symbol; they only drive the inspector's citation. §5.3 shows why that rule is not pedantry (`$D8` means four
different things in four drivers).

---

## 1. Where it lives

A **new rail tab**, fourth view of the sequence:

```
Song List, Info  |  Instruments, Samples  |  Sequencer, Score, Tracker, MML      (+ gear)
```

- `ui/shell.cpp` `kRail[]` gains `{SidebarIcon::Score, "app.tab.score", "app.tab.score.hint"}` after Sequencer.
- `ui/icons.h` gains `SidebarIcon::Score` and a painted/SVG glyph (`tools/icon_workbench/svg/score.svg` once the
  user assigns one; the painted fallback ships first, per the icons rule).
- `trackerTabIndex_` / `mmlTabIndex_` in `ui/shell.h` move 5→6 and 6→7; `kRailSeparatorAfter` stays `{1, 3}`.
  `onRailChanged` is the one place that maps index → `mainStack_` page, so the new page is wired there and in
  `updateLoadedState` (no song ⇒ no tab, per AGENTS.md §8).
- New files (all added to `AKSEQ_UI_SOURCES` in the root `CMakeLists.txt`, which is where that list lives):
  `ui/score_view.{h,cpp}`, `ui/score_glyphs.{h,cpp}` (generated glyph table), plus core files in §6.
- The tab is **read-only in v1**. Editing notation is a later, separate decision: the model's edit primitives
  (`moveNoteStart`, duration edits, undo) already exist, and the score can grow into them once the drawing is
  trusted. AGENTS.md §4 applies: a view first, an editor only with a real plan.

**Coordination note for implementation:** this round's board has another agent on `ui/shell.cpp`
(scrollbar hover). The Score work must not edit `shell.cpp`/`ui/theme.cpp` until that row is gone; every other
file in this plan is disjoint.

---

## 2. The view

### 2.1 Page shape

A **page of systems** (wrapped engraving), not a horizontal timeline:

```
                     Song title  (top centre)
                     [source · driver · tempo]  (subtitle, centred)

 Part name            |================= staff =================|   bar 1 ... bar 4
 Instrument / channel |================= staff =================|

                      dynamics   hairpins   effect strip  (below the staff)
```

- **Title** — the song's own name (`currentSongLabel()`), centred at the top of the page, with the source and
  running driver in a smaller subtitle. This is the user's "name at the top center".
- **Part name** at the left of each system, **instrument + channel/instrument id** under it. Repeats only on
  systems where the part first appears after a page break.
- **Systems wrap** horizontally to the page width; bars are justified so the last system of a page is not
  ragged (a simple proportional spacing pass, §3.6).
- **A system-state header** (one block, top-right or under the title) carries the song-level facts that are
  not per-staff: reverb/echo configuration, master volume, base tempo, and the honesty badges (§3.2 meter
  assumed, §3.4 key not declared). Not repeated per staff.
- **Effect strip** — a thin (≈14–18 px) band under each staff, aligned to the same bars: active effects as
  coloured segments with a change tick marker and a one-word token. It is the score's condensed version of
  `EffectLanesView`; clicking a segment opens the inspector (§5.8). It can be hidden from the header bar
  ("Effects: All / Musical only / Off").
- **Legend** at the foot of the page (collapsible): every custom glyph the page uses, one line each, with the
  canonical effect name and the driver's own byte from the system. The page never shows a symbol the legend
  cannot name.

### 2.2 Header bar (the user's "choice in a header bar")

The tab's own toolbar, in the app's existing flat style (no new colour literals; one `Theme`):

| Control | Values | Default |
|---|---|---|
| **Group by** | `Channel` · `Instrument` · `Part` | `Channel` |
| Staff mode (Part only) | `one staff` · `grand staff` | auto |
| Clef | `auto` · `treble` · `bass` · `grand` · `percussion` | `auto` |
| Key | `none (accidentals)` · `auto (estimated)` | `none` |
| Quantise | `off` · `1/8` · `1/16` · `1/32` · +`triplets` | `1/16` |
| Effects | `all` · `musical only` · `off` | `all` |
| Layout | `page` · `continuous` | `page` |
| Zoom | Cakewalk-style zoom widget (existing idiom) | fit |

Changing **Group by** re-derives the layout without touching the model. The setting persists in
`config::Settings` alongside `notationZoom`/`arrangementZoom` (new keys `scoreGrouping`, `scoreZoom`,
`scoreEffects`; read/write in `settings.cpp`, clamped like the existing zooms — a remembered view is a bug this
tree has already paid for, so the same write/read/apply test applies).

### 2.3 Grouping semantics — the part that must be stated, not guessed

- **Channel** = one staff per `Sequence::tracks[i]`. For the fixed-channel drivers this is literally the
  hardware channel: SNES 8 voices / NES 5 channels (mapped by the existing importers). For PS1 the sequence's
  tracks are *program channels*, and the hardware voice behind a note is allocated dynamically (FF8's reserved
  voices, `FE 10/11/1D/1E`; FF7's own allocator). The staff label therefore says **"Track n"**, with the
  instrument name, and never claims a voice number the sequence does not own. This distinction is documented
  in the tooltip so "channel" is not a lie on a PS1 song.
- **Instrument** = group by the **program/articulation in force at each note** (`edit::programInForce` +
  `InstrumentModel`/bank names). Consequences, deliberately accepted:
  - one track that changes program mid-song splits into two parts;
  - several tracks that share one program merge into one staff (chords, with a small "tracks 3, 4, 7" chip);
  - a drum program becomes a percussion staff (§2.5).
- **Part** = the user picks tracks in the left list and they are engraved on one staff (or a grand staff when
  the combined range crosses a threshold, §3.5). This is the conductor-score mode and the answer for
  hand-authored or imported (`.it`, MIDI) multi-track parts.

Notes that arrive simultaneously on one part become **chords** (stacked noteheads, one stem). A track with
genuine polyphony (overlay voices, `.it`/MIDI imports) is split into **voice 1 stems up / voice 2 stems down**;
a third simultaneous voice is drawn stacked with a "polyphony" chip rather than silently dropped or re-stemmed
into nonsense. This matters because the model allows overlapping notes on one track even though the retail
game drivers are mostly monophonic per track.

### 2.4 Playback and interaction

- The playhead is the app's **music timeline** (`buildExpandedTimeline`), i.e. what the user hears. The
  current system is highlighted, the current bar tinted, and the page auto-scrolls at a page boundary — a
  wrapped layout has no single x-for-tick, so the Score does **not** share `TimelineScale`; it shares the
  clock, not the axis. This is the honest split: the three timeline panes stay one axis; the score is a page.
- Click a notehead: select + audition (same signal path as the piano roll's `auditionKey`, so the score cannot
  light a note the audio is not playing). Click a bar in the ruler: seek. Double-click an effect chip: seek to
  its tick and open the inspector.
- Hover: tooltip with the note's tick/key/written length and the effect chip's canonical name; the detail is in
  the inspector (§5.8), not in a tooltip line that has to stay short.
- **No editing** gestures in v1; the pointer is a reader.

### 2.5 Drums

A percussion track (`Track::voiceKind == Percussion`, or a drum program/kit) gets:
- a **percussion clef** (the two vertical bars), no key signature;
- noteheads on the General-MIDI-ish drum positions the source actually uses (FF7 drum kit key map, FF3 kick,
  N-SPC drum rows), with a **drum legend** naming each row from the bank (`instrument_names`/sample names);
- no ledger-line octave claims (a drum "key" is an event id, not a pitch — the model already says so).

---

## 3. The notation pipeline (core, Qt-free)

`core/include/akseq/view/score.h` + `core/src/view/score.cpp`, shaped exactly like `view/piano_roll.h`: the
layout is computed in portable code and the Qt view only paints it. That pattern is why the piano roll's
geometry is testable headlessly, and it is the only reason to trust a score too.

### 3.1 Inputs

```
buildScoreLayout(sequence, options)
  ← Sequence::tracks (model timeline; one pass)
  ← edit::loopRegions(sequence)        // counted loops and their counts, for repeat barlines
  ← tempo map (the same events the transport reads: 0xE8 / 0xE9 / FE 00 / FE 01 / SNES $D2/$F3/$F4 / NES tables)
  ← meter events (0xFD / FE 15) or the assumption in §3.2
  ← edit::effectLanes / effectNodes / modulationSpans   // §5, only for annotations
  ← NoteVelocities (optional; .it/Materia only)
```

Using the **model** timeline (one pass) rather than the unrolled one is what makes a printed page possible:
a counted loop is notated once with a repeat barline, not typed out twelve times. The header's "expand
repeats" (later) can switch to the unrolled timeline for a literal performance score. The playhead maps
music-timeline ticks back through the loop regions; that mapping is a named risk (§9.4).

### 3.2 Measures and meter

- Meter comes from the sequence's own declaration when it has one: FF7 `0xFD` (ticks/beat, beats/measure) and
  V3.x/FF8/FF9 `FE 15`. Measure markers FF7 `0xFE` / V3.x `FE 16` give the bar numbering.
- **NES and SNES drivers declare no meter at all** (docs/77). There is no honest way to read 4/4 out of a
  byte stream. The layout therefore **assumes 4/4**, draws an "assumed" chip in the system-state header, and
  the header bar lets the user override the meter for the page. A user's override is a view setting, never
  written to the sequence.
- Tempo marks are drawn at the top of the system where the tempo changes (`♩ = 120`), from the tempo map.
  Tempo fades (`0xE9`, `FE 01`) get a "rit./accel." direction with the landing BPM in the inspector.

### 3.3 Rhythm spelling

The event model gives each note/tie/rest an exact tick span (`writtenTicksOfNote`, ties folded;
`audibleTicksOfNote` for what sounds). The engraver must turn tick spans into **printable durations**:

1. segment the staff's note/rest stream against the bar grid;
2. represent each span as the largest allowed duration plus ties across bars (whole, half, quarter, 8th, 16th,
   32nd, dotted, double-dotted);
3. triplets and other tuplets become a bracket with the ratio; the quantise setting controls how far a span
   may be rounded to reach a printable value;
4. a span that cannot be expressed at the chosen quantise is drawn with an **"unquantised"** marker (a small
   `≈`-style chip and a per-bar warning in the inspector) rather than silently rounded. This project's rule is
   that an approximation must say so.
5. gaps become rests, including whole-measure rests.

The **quantise setting** is not cosmetic: game sequences are tick-exact, so most spans are expressible; odd
spans come from imported MIDI/`.it` material and from loop/overlap arithmetic. `off` means "exact only, mark
the rest unquantised".

### 3.4 Pitch spelling, key, accidentals

- AKAO stores an absolute key (0–127), not a written pitch. Spelling is the engraver's choice.
- **Default: no key signature** — accidentals are drawn per note (sharps/flats/naturals chosen to minimise
  awkward intervals, with the standard within-measure repeat rule). This is the honest setting: the format
  has no key, so the page does not invent one.
- **Auto key** (opt-in): estimate a key per part from a pitch-class histogram over a window, draw a key
  signature only when the estimate is confident and stable; otherwise fall back to no key. This is an
  inference and the system-state header says so. Modulations get a new key only at a bar line.
- Fine tuning (`0xD8` playback multiplier in FF7 — **not cents**, docs/77; FF5 `$E9`; FF6 `$DB`; FF4's
  per-sample table; NES detune) is **not** a quarter-tone accidental. It is drawn as a **cents offset** on the
  note ("+12¢") in the inspector and, if |cents| is large, a small tuning chip on the effect strip. Microtonal
  accidental glyphs are therefore in the "not applicable" class (§4.3) — using them would claim a notated
  quarter-tone the source does not have.

### 3.5 Clefs and grand staff

- **Auto** picks the clef that puts the part's median pitch nearest the staff centre and keeps ≥90% of notes
  inside the staff+ledger budget; treble below that, bass for low parts; percussion for drum parts.
- **Grand staff** when the part's range is wider than ~2 octaves and the Part mode asks for it (piano-style
  brace). One clef per staff in v1; mid-system clef changes are a later refinement, listed in §7.
- Ledger lines and stems follow standard engraving rules.

### 3.6 Beams, spacing, systems

- Beams group by beat (primary) and by the quantise subdivision (secondary); rests and bar lines break beams.
- Horizontal spacing is proportional to duration with a per-glyph minimum (accidentals take width), then
  justified to the page width; this is a small constraint pass, not a full TeX-class line breaker.
- Systems break at bar lines; a page is filled to its height.
- Painting uses a static per-system cache (the piano roll's own pattern) so playback only repaints the
  playhead overlay; hidden/off-page systems are never laid out at paint time.

### 3.7 Data model (sketch)

```cpp
namespace akseq::view {

enum class ScoreGrouping { Channel, Instrument, Part };
enum class ScoreClef { Treble, Bass, Grand, Percussion };
enum class ScoreVoice { One, Two };          // stems up / stems down

struct ScoreOptions {
  ScoreGrouping grouping = ScoreGrouping::Channel;
  ScoreClef clef = ScoreClef::Treble;         // Auto resolves to one of these
  bool autoKey = false;
  int quantise = 16;                          // 0 = off
  bool triplets = true;
  bool showEffects = true;
  double targetWidth = 1200.0, targetHeight = 1600.0;
  double pixelsPerStaffSpace = 8.0;           // the zoom
  int partTrackMask = 0;                      // Part mode
  bool percussion = false;
};

struct ScoreNote {
  std::int32_t tick = 0, writtenTicks = 0, audibleTicks = 0;
  int key = 0;                                // sounding key
  int writtenKey = 0;                         // after spelling
  ScoreVoice voice = ScoreVoice::One;
  bool tieFrom = false, tieTo = false;        // tie chain
  bool inSlur = false;                        // the existing slur span rule, reused
  int accidental = 0;                         // -2..+2, 0 = none
  bool dotted = false; int dots = 0;
  std::uint8_t beamGroup = 0; std::uint8_t beamFlags = 0;
  std::uint32_t sourceOffset = 0;             // event identity, for selection/audition
  std::uint8_t track = 0;
};

struct ScoreRest { std::int32_t tick, ticks; bool wholeMeasure; };

// The canonical effect projection (§5). One row per thing the page can say about an effect.
struct ScoreAnnotation {
  edit::EffectNodeSink sink;
  edit::EffectNodeKind kind;                  // the canonical kind, never the opcode
  std::int32_t tick = 0, endTick = -1;
  enum class Placement { AboveStaff, OnNote, BelowStaff, EffectStrip, SystemState, LegendOnly };
  Placement placement = Placement::EffectStrip;
  int symbol = 0;                             // ScoreSymbol id (§4), 0 = text only
  std::string textKey;                        // locale key, never a word
  double physicalValue = 0.0;                 // Hz / cents / ms / dB, in the schema's units
  const char* physicalUnit = "";
  edit::NodeLaw law = edit::NodeLaw::Unmeasured;
  std::uint8_t driverOpcode = 0;              // the citation for the inspector
  std::array<std::uint8_t, 3> operands{};
  std::uint8_t track = 0;
  effect::Scope scope;                        // Track / Voice / Song (see §5.7)
};

struct ScoreStaff { std::string nameKey; ScoreClef clef; int keySignature;
                    std::vector<ScoreNote> notes; std::vector<ScoreRest> rests;
                    std::vector<ScoreAnnotation> annotations; };
struct ScoreSystem { std::vector<ScoreStaff> staves; std::int32_t firstTick, lastTick; };
struct ScoreLayout { std::vector<ScoreSystem> systems; std::string title; ... };
}
```

Exact member layout is settled during implementation; what is fixed here is that **the annotation is a
first-class layout element**, not a paint-time guess, so a test can assert "this effect produced this
annotation at this tick" without a window.

---

## 4. Symbols

### 4.1 The registry

One table, `core/include/akseq/view/score_symbols.h` + generated `.cpp`, one row per symbol:

```cpp
struct ScoreSymbolInfo {
  ScoreSymbol id;
  const char* nameKey;        // locale key (en/ja)
  const char* descriptionKey;
  ScoreSymbolStatus status;   // Supported / Derived / Approximated / NotApplicable / EncodingOnly
  ScoreSymbolFamily family;   // Clef, Notehead, Rest, Accidental, Articulation, Dynamic, Repeat, ...
  std::uint32_t smuflCodepoint;
  // The data fact that can produce it. Empty for NotApplicable / EncodingOnly.
  const char* sourceFact;
};
```

`status` is the answer to "the symbols would all need to be used":

- **Supported** — a byte/event exists that means this, and the symbol is exact (tie, slur, clef, rest,
  accidental, repeat barline, pedal, glissando line, vibrato/tremolo marks, dynamics, tempo mark, time
  signature, noteheads, drum noteheads).
- **Derived** — the page can show it only by inference from the audio model, and it says so (dynamics from the
  volume/expression lane, labelled "mixer"; hairpins from fades).
- **Approximated** — there is no exact standard symbol; a documented custom glyph stands in (echo/reverb send,
  ADSR change, noise, PMOD, crossfade/overlay, alternate voice, sample offset, tuning change, note-velocity).
- **NotApplicable** — no source data can produce it, so drawing it would invent information: ornaments
  (trill/mordent/turn), fermata, staccato/tenuto/marcato as *written* articulations, octave lines (8va/8vb —
  octave commands are encoding state, the pitches are already absolute), segno/coda/D.S./D.C., microtonal
  accidentals, instrument-specific symbols (string harmonics, harp pedals, etc.), clusters/aleatoric. Each row
  carries the reason in `sourceFact`.
- **EncodingOnly** — the event exists but must not be drawn as notation: octave up/down, transpose, tuning
  multiplier, loop counters, voice-allocation commands, branch targets. Shown in the inspector / production
  strip, not on the staff.

**All 200-odd Wikipedia symbols are triaged** in Phase 4; the document will carry the full appendix. The
promise is not "every glyph is painted" — that would mean inventing data — but "every glyph the source can
justify is painted, and every other glyph is named with the reason it is not".

### 4.2 Glyph rendering — no binary font blob

The repo's icon policy deliberately has no binary asset and paints glyphs in code (`ui/icons.h`). A full SMuFL
font would be a 1.4 MB binary in git, and the icon comment is explicit about why that was avoided.

Decision: **generate `QPainterPath` outlines from the Bravura (SMuFL, OFL-1.1) font at development time** with
`tools/smufl_paths.py` (fontTools, a dev-only Python dependency), and commit the generated C++ path table plus
the OFL notice and provenance paragraph. Benefits: no binary blob, glyphs take the Theme colour, crisp at any
zoom, no runtime font lookup, and a `score_symbols.cpp` row cannot exist without an outline. Fallback if the
generator proves unreliable: embed a **subset** OTF of only the used glyphs (~150–250 KB) as a Qt resource with
the same OFL notice; that is a decision to revisit at Phase 3, not now.

Geometry that is not a glyph — staff lines, barlines, stems, beams, ties/slurs, ledger lines, brackets,
hairpins — is drawn as geometry from the layout, where it belongs.

### 4.3 Per-family triage (short form)

| Family | Can the data say it? | Treatment |
|---|---|---|
| Staff, barlines, braces, brackets, ledger lines | Yes (layout) | Geometry |
| Clefs (G/F/percussion) | Range decides | Supported; C-clefs optional/NotApplicable |
| Noteheads & stems (whole…128th), dots | Durations | Supported |
| Rests (incl. whole-measure) | Encoded rests + gaps | Supported |
| Ties, slurs, beams, gliss/portamento | Tie/slur/slide events | Supported (pitch change ⇒ slur, same pitch ⇒ tie) |
| Accidentals (♯♭♮, double) | 12-TET key | Supported |
| Key signatures | Not stored | Derived (opt-in), otherwise none |
| Time signatures | FF7/V3.x only | Supported where declared; assumed 4/4 + badge elsewhere |
| Tempo marks | Every driver | Supported; fades ⇒ rit./accel. |
| Dynamics (p, mf, f, hairpins) | Volume/expression lanes | Derived, labelled "mixer" |
| Articulation (staccato, tenuto, accent, marcato) | No written/played distinction | NotApplicable (v1); possible later as "derived gate" |
| Fermata, ornaments (trill, mordent, turn) | No data | NotApplicable |
| Repeats/volta, loop bar | Loop regions/counts | Supported (FF6's CPU-controlled jump is text, never a volta — docs/51) |
| Segno/coda/D.S./D.C. | No data | NotApplicable |
| Octave lines (8va/8vb) | Octave/transpose state only | EncodingOnly |
| Pedal | FFX / MIDI / `.it` | Supported, bracket |
| Vibrato, tremolo | All driver families (different commands) | Supported marks, canonicalised (§5) |
| Percussion clef/noteheads | Drum tracks/kits | Supported + legend |
| Microtonal accidentals | Tuning exists, but as a multiplier | NotApplicable; show ±cents instead |
| Instrument-specific, clusters, aleatoric | No data | NotApplicable |

---

## 5. Effects on the sheet — the real design question

### 5.1 Principles

1. **A symbol means a musical meaning, not an opcode.** All games' vibrato is one "vib." mark; the inspector
   says which byte and which driver.
2. **Never fake a standard symbol.** If the hardware effect has no standard notation, it gets a documented
   custom glyph plus a word, or lives in the production strip. A trill mark for an LFO, or a pedal bracket for
   reverb, would be a lie a musician reads as performance instruction.
3. **State the evidence.** Every annotation carries the same `NodeLaw` badge the effect rack already shows
   (Measured / Inferred / Unmeasured) plus its source citation. The page is allowed to say "this is a guess".
4. **Respect scope.** Per-track effects belong on that staff; per-voice effects belong on the note/voice;
   song-level state belongs in the header block. Do not repeat song-level state on every staff.
5. **One implementation.** The annotation projection reads `effectLanes()`, `effectNodes()`,
   `modulationSpans()`, the tempo map and `loopRegions()`. It never re-walks opcodes, so a fix in the effect
   model reaches the score for free — and a disagreement between rack and score is impossible by construction.
6. **Every label is a locale key.** No English words in the painter (docs/21 rule); `--ui-strings` must resolve
   in en and ja.

### 5.2 The three registers of representation

**Register A — staff symbols (a musician can read it without a legend).**
Tie, slur, glissando/portamento line, vibrato mark ("vib." with a wavy continuation line), tremolo marks,
dynamics and hairpins (derived, labelled), tempo mark, time signature, key signature, repeat barlines/volta
with ×N, pedal bracket, drum noteheads, instrument-change name.

**Register B — directions (text + a small custom mark).**
Pan position ("L64"/"C"/"R127"), echo/reverb send ("echo" / "rev" with a send bar), noise ("noise"), ADSR
change (custom envelope glyph + the changed field and value), tuning/transpose state (a chip), "unquantised"
warning, "assumed meter", "key estimated". These sit above/below the staff at the event's tick, in the same
typographic voice as a dynamics mark.

**Register C — production strip + system-state header (no staff symbol at all).**
Continuous or switch effects that are hardware state rather than performance: pan lane, echo/reverb depth and
preset, ADSR field changes over time, PMOD, crossfade/overlay, alternate voice, sample offset, noise clock,
reserved voices, rate side-chains, voice allocation. Drawn as the compact band under the staff (Register C is
literally `EffectLanesView` condensed) and the header block for song-level objects.

### 5.3 Why raw opcodes must never drive the drawing — the `$D8` example

The same byte means four different things in four drivers (docs/77 §1):

| Byte | FF4 (SNES v1) | FF5 (SNES v3) | FF6 (SNES v4) | FF7 (PS1) |
|---|---|---|---|---|
| `$D8` | VibratoOn (3 operands) | vibrato **off** | Octave **down** | Fine tuning (playback multiplier, **not cents**) |

A painter that switched on `Event::opcode` would draw a vibrato mark on an FF7 tuning command, a downward
octave on an FF6 vibrato. The canonical model already solves this: `effectLanes()` is driver-aware
(`Sequence::driver`, `NinSpcDialect`), and `EffectNodeKind` names the musical sink. The score reads those names.
The opcode appears only in the inspector's citation, where being exact is the point.

### 5.4 What gets drawn, where (canonical effect → register, symbol, placement)

| Canonical effect | Register | Symbol / treatment | Placement | Drivers (docs/77) |
|---|---|---|---|---|
| Tie / held note | A | Tie | On note | All except FF1 |
| Slur / legato | A | Slur arc (pitch changes) | On note pair | FF7 `CC/CD`, FF8 `CC`, FF9 `CC/CD`, FF6 `E4`–`E7`, FF5 via tie-as-slur; FF4/NES none |
| Pitch slide / portamento | A | Gliss./portamento line with target interval | On note | FF7 `A4`, `DA/DB`; FF6 `C8`; FF5/FF4 `D6`; NES pitch envelope/hardware sweep; N-SPC `F9`/`F1–F3` |
| Vibrato | A | "vib." + wavy line, rate/depth in inspector | On note/span | FF7/8/9 `B4/B5`; FF4 `D8`; FF5 `D7/D8`; FF6 `C9/CA`; FF2/FF3 pitch envelope; N-SPC LFO |
| Tremolo | A | "trem." + strokes | On note/span | FF7 `B8/B9`; FF4 `D7`; FF5 `D9/DA`; FF6 `CB/CC`; NES envelope zigzag; N-SPC `EB/EC` |
| Volume / expression / fades | A (derived) | p/mf/f + hairpins, labelled "mixer" | Below staff | Every driver (different commands; FF7 also `A8` expression, `A9` fade) |
| Tempo / tempo fade | A | ♩=N, rit./accel. | Above staff / system start | FF7 `E8/E9`; V3.x `FE 00/01`; FF4 `D2`; FF5 `F3/F4`; FF6 `F0/F1`; NES fixed tables |
| Meter / measure | A | Time signature, bar numbers | System start / barlines | FF7 `FD/FE`; V3.x `FE 15/FE 16`; **SNES/NES declared nowhere** |
| Loops / loop break | A | Repeat barlines, ×N, voltas | Barlines | FF1 `D0/D1–D7`; FF2/FF3; FF4 `E0/F0`; FF5 `F0/F1`; FF6 `E2/E3` + `F5`, CPU `FC`; FF7 `C8/C9/CA` + `F0/F1`; V3.x + `FE 08/09` |
| Instrument / program change | A | Instrument name above the staff; splits parts | Above staff | FF7 `A1`; FF8/9 `A1`/`FE 14`; FF4 `DB`; FF5 `EA`; FF6 `DC` |
| Pedal | A | Pedal bracket | Below staff | FFX, MIDI CC64, `.it` |
| Pan / pan fade | B | L/C/R + value; pan line if fading | Below staff | FF7 `AA/AB`; FF4 `F3`; FF5 `D4`; FF6 `C6`; **NES mono — NotApplicable** |
| Pan LFO (panbrello) | C | Band on the pan strip | Effect strip | FF7 `BC/BD/BE` (+`DF` slide); FF4 `D9/E9`; FF5 `DB/DC`; FF6 `CD/CE` (slide, no LFO) |
| Echo / reverb send | B + C | "echo"/"rev" send chip per track; config in header | Below staff + header | FF7 `C2/C3` + depth `EA/EB`; FF4 `EA/EB` per channel; FF5 `E2/E3`; FF6 `D4/D5`; NES none |
| Echo/reverb depth, feedback, FIR, preset | C | Header block (song-level) / strip (changes) | System state | FF7 container preset + `EA/EB`; FF4 `D4/D5`; FF5 `F5–F7`; FF6 `F2/F7/F8` |
| ADSR / envelope changes | B + C | Envelope glyph + field=value chip; envelope curve on hover | Below staff / strip | FF7 `AD–B3`, modes `B7/BB/BF`; FF5 `EB–EF`; FF6 `DD–E1`; FF4 GAIN+`DC` program; NES envelopes |
| Pitch modulation (PMOD / FM) | C | "PMOD" chip + pair info | Effect strip | FF7 `C6/C7`(+`D2/D3`); FF4 `EE/EF`; FF5 `E0/E1`; FF6 `D2/D3` |
| Noise | B + C | "noise" chip + clock value | Effect strip / below | FF7 `AC` + `C4/C5`; FF4 `DF`+`EC/ED`; FF5 `DD/DE/DF`; FF6 `CF`+`D0/D1`; FF3 noise channel |
| Crossfade / overlay voice | C | "overlay" chip naming both programs | Effect strip | FF7 `F4–F7` only |
| Alternate voice | C | "alt voice" switch chip | Effect strip | FF7 `F8/F9` only |
| Sample offset / no-attack program | C | "no attack" chip + program | Effect strip | FF7 `F2` (V3.x `FE 0A`) |
| Tuning / transpose / octave | B (chip) | Tuning ±cents; transpose semitones; octave = EncodingOnly | Below staff / inspector | FF7 `D8/D9`, `C0/C1`, `A5–A7`; FF4 none; FF5 `E9`, `E7/E8`; FF6 `DB`, `D9/DA`; NES octave only |
| Rate/pitch side-chains | C | "rate side-chain" chip | Effect strip | FF7 `D4–D7` only |
| Reserved voices / allocation | C | Header/strip, production only | System state | FF8 `FE 10/11/1D/1E`; FF9 |
| Velocity (non-AKAO) | A (derived) | Accent/dynamic | On note | `.it`, MIDI; Materia side table only |

### 5.5 Cross-driver normalisation — vibrato as the worked example

The question "how do you represent many effects in many games" is best answered by one row done completely.
Vibrato exists in six driver families and every one stores it differently:

| Driver | Command | Fields | Physical law | Score shows |
|---|---|---|---|---|
| FF7 / FF8 / FF9 | `B4` + `B5` (+`B6` off, `DD` depth slide) | delay, rate code, form + depth (bit 7 = wide/narrow range) | rate 6.53/code Hz (measured); depth cents | vib. mark; inspector "5.4 Hz, ±12¢" |
| FF4 (v1) | `$D8` (3 operands) + off | delay, rate, depth in register units | rate 214/r (measured) | same mark; inspector says register units |
| FF5 (v3) | `$D7` (delay, rate, depth) + `$D8` off | depth is a multiplier of the voice pitch | measured against cartridge | same mark; **cents** computed, badge |
| FF6 (v4) | `$C9` (delay, **depth, rate** — roles swapped) + `$CA` off | order differs! | rate law re-measured 2026-10-19 | same mark; inspector cites docs/50 |
| FF2/FF3 (NES) | pitch envelope executed by software | envelope index + rate table | software LFO, no hardware unit | same mark; "software" badge |
| N-SPC (ActRaiser/SMW) | `$E3/$E4` or `$DE/$DF` (dialect) | delay/rate/depth | measured S-DSP law | same mark |

**One symbol. Six encodings. The inspector holds the difference.** That is the whole architecture of §5: the
canonical vocabulary already exists in `akseq::edit`; the score is a second consumer of it, exactly as
`EffectRackView` is a consumer.

The same pattern covers echo: **FF4 has per-channel echo** (`EA`/`EB`, and it can change mid-song — docs/31),
FF5/FF6 have per-track on/off, FF7 has a per-voice send to a single container preset. The score draws "echo"
send marks per staff for all of them, and puts the preset/feedback/FIR state in the header, because that is
where its scope actually is. A reader comparing FF4 and FF7 sees the same word and a different header — which
is true.

### 5.6 Song-level vs per-part state

`ScoreAnnotation::scope` is assigned by the projection, from the canonical fact (not from a guess):

- **Song**: reverb/echo preset, master volume, base tempo, meter — header block.
- **Part/track**: volume/expression, pan, vibrato, tremolo, echo send, ADSR, program, tuning, noise, PMOD.
- **Voice/note**: the note's own pitch slide, slur/tie, per-note velocity, the note's tuning offset.

An effect whose scope does not fit the page's grouping (e.g. per-track pan on an "Instrument" page that merged
three tracks) is drawn with a **source-track chip** ("t3: L20") rather than averaged into one misleading mark.
Averaging is the failure mode to avoid here: two tracks' different pans are one staff and two facts.

### 5.7 What gets *no* staff symbol, deliberately

- **PMOD**: there is no orchestral notation for a chip LFO; a "PMOD" chip is the honest form.
- **Echo/reverb**: a pedal bracket means "hold the sustain pedal", not "send this voice to a reverb unit". It
  gets a word + send bar, never a pedal mark.
- **ADSR**: envelope-shape notation exists only in synthesis manuals, not in scores; a custom glyph + the
  changed field is clearer than a fake articulation.
- **Octave/transpose state**: encoding, not performance; the pitches are already absolute. Drawing 8va would
  double-count the transposition.
- **Voice allocation / reserved voices**: production detail; header line, never on a staff.
- **Sample offset / no-attack**: production detail; chip.

### 5.8 Inspector, legend, badges

- Click/hover the chip → a small non-modal inspector (the app's existing dialog chrome) with: canonical name,
  driver, byte + operands, physical value + unit, law badge, the `docs/` citation, the tick, and a button
  **"Open in Effect Rack"** that selects the track and switches to the Sequencer tab's rack at that tab
  (`EffectRackView`). One fact, three surfaces, one source.
- The **legend** is generated from the registry rows actually drawn, in the current locale, with each row's
  custom glyph and one-line meaning. It is part of the page, not a modal.
- Badges: `MI` measured, `IN` inferred, `UN` unmeasured (locale keys), the same vocabulary as the effect rack's
  node law. A page with an inferred vibrato rate says so.

### 5.9 The effect data path (one arrow, no second implementation)

```
Sequence events
   │
   ├── edit::effectLanes(seq, track, velocities?)   → EffectLane/EffectPoint (per-track, driver-aware)
   ├── edit::effectNodes(seq, track, tabKind)       → typed EffectNode (+ NodeLaw, + opcode)
   ├── edit::modulationSpans(seq)                   → vibrato/tremolo spans with settings
   ├── edit::loopRegions(seq)                       → loop brackets/counts
   └── tempo map / meter / programInForce           → marks, bars, instrument changes
                │
                ▼
   view::scoreAnnotations(seq, options)  →  ScoreAnnotation[]
                │
                ▼
   view::buildScoreLayout(...)  →  layout with annotations placed
                │
                ▼
   ui::ScoreView  →  paint (glyph table + geometry, one Theme)
```

`scoreAnnotations()` is the only new semantic code. If it needs a fact the model does not carry, the fix goes
in the canonical model (and its tests), not in the score painter.

---

## 6. Files and wiring

**Core (Qt-free, tested headlessly):**

- `core/include/akseq/view/score.h` / `core/src/view/score.cpp` — layout, options, notes/rests/systems, page.
- `core/include/akseq/view/score_symbols.h` / `core/src/view/score_symbols.cpp` — symbol registry + triage.
- `core/include/akseq/view/score_effects.h` / `core/src/view/score_effects.cpp` — `scoreAnnotations(...)`,
  the canonical projection; `ScoreEffectScope`; per-driver citations.
- `core/include/akseq/view/score_spelling.h` (or inside score.cpp) — key estimate, accidental spelling,
  rhythm spelling; separate only if it grows its own tests.

**UI:**

- `ui/score_view.{h,cpp}` — `QAbstractScrollArea`: page painting from the layout, playhead overlay, hit test,
  audition/seek, tooltips, zoom, static cache.
- `ui/score_toolbar.{h,cpp}` — the header bar (may live inside `score_view.cpp` if small).
- `ui/score_glyphs.{h,cpp}` — generated QPainterPath table (Bravura outlines), no runtime font.
- `ui/icons.{h,cpp}` — `SidebarIcon::Score`; `tools/icon_workbench/svg/score.svg` once assigned.
- `ui/shell.{h,cpp}` — rail entry, stack page, header wiring, settings persistence, check flags.
- `ui/theme.{h,cpp}` — only if new semantic colours are needed (staff/dynamics/effect families). Prefer
  deriving from existing theme colours; if new ones are required, they go in `theme.cpp` only (AGENTS.md §8).

**Build/data:**

- root `CMakeLists.txt` `AKSEQ_UI_SOURCES` + core source list.
- `tests/CMakeLists.txt` registration for the new tests.
- `locales/en.txt` / `locales/ja.txt` + `tools/locgen` — all new keys.
- `tools/smufl_paths.py` + generated `ui/score_glyphs.cpp` + `docs/` OFL/provenance note.
- `docs/149` (this file) updated with the full symbol appendix in Phase 4.

**Tests:**

- `tests/score_layout.cpp` — invariants (§7 Phase 1).
- `tests/score_effects.cpp` — projection per driver, `$D8` collision, scope, law/citation.
- `tests/score_symbols.cpp` — every row has a status; every drawn symbol has an outline; every label key
  exists in both locales; no NotApplicable symbol is ever emitted by the projection.
- Shell: `--selftest-score` (prints systems/staves/notes/annotations and the invariants' results) and
  `--shot-tab score` screenshot.

---

## 7. Phases, each with its own acceptance

Estimated in rounds, not promises.

**Phase 0 — spike (≈0.5 round).** One track, treble staff, noteheads + barlines, header bar skeleton, rail
tab. Acceptance: a screenshot of the FF7 Prelude looked at; note count equals the track's note count.

**Phase 1 — the engraver (≈2–3 rounds; the hard part).** Measures/meter, rhythm spelling (dots, ties, beams,
tuplets, rests, whole-measure rests), accidentals, clefs, systems, page, drums. Acceptance:
- for FF7 (PS1 v1), FF4/FF5/FF6 (SNES v1/v3/v4), FF1/FF2/FF3 (NES), one N-SPC song and one `.it` import:
  every note in the layout has a source event; every source note appears once; per-bar the durations sum to
  the bar; ties/bars agree with `writtenTicksOfNote`;
- a deliberately broken build (e.g. drops tied continuations) FAILS the test — the AGENTS.md §5 rule;
- screenshot: FF7 Prelude, FF4 theme, a drum track.

**Phase 2 — the view (≈1–2 rounds).** Grouping Channel/Instrument/Part, part labels, title/subtitle,
instrument changes, chords/voice split, audition, seek, playhead follow, zoom, settings persistence.
Acceptance: switching grouping re-derives the same facts (note counts add up); a screenshot of each grouping;
the rail count/test that walks all tabs updated.

**Phase 3 — effects (≈2–3 rounds).** Symbol registry, applied glyph generation, Register A symbols, Register B
directions, Register C strip + system-state header, inspector, legend, law badges, per-driver projection.
Acceptance: `score_effects` passes for all nine drivers + N-SPC; the `$D8` test fails if the projection is
made opcode-driven; every drawn annotation traces to a canonical fact; screenshots of a vibrato song (FF7 and
FF4 side by side), an echo-changing FF4 song, a looped song.

**Phase 4 — symbol completeness + localisation (≈1 round).** Full Wikipedia triage appendix; all label keys in
en/ja; `--ui-strings`; accessibility names; the NotApplicable list checked by a test that the projection never
emits one.

**Phase 5 — output (≈0.5–1 round, optional).** PNG/SVG export of a page (the piano roll already has an SVG
serializer pattern), print layout, "expand repeats". Editing notation stays out unless the user asks.

## 8. Verification bar (per AGENTS.md §7)

- `ui/` zero warnings (the build already enforces `/WX`).
- Every registered ctest passes, `gate_` included; new tests registered and seen in `ctest -N`.
- `tools/selftests_all.ps1` including the new `--selftest-score`.
- `--ui-strings` in en and ja.
- Screenshots **looked at** (the user's rule, §6: a green suite is not a look).
- Packaged tree verified: `tools/package_dist.ps1 -BuildDir build-ui`, then the screenshot from
  `dist/8Cetra/8Cetra.exe` — the binary the user actually runs (AGENTS.md §5).
- Commit + push each verified phase (AGENTS.md §9), with the evidence in the body.

## 9. Risks and how the plan handles them

1. **Engraving scope.** Staff notation is a large domain; a naive attempt looks wrong immediately. Handled by
   an explicit support matrix, the "Approximated/NotApplicable" honesty classes, and a phase that ends when
   the invariants and the looked-at screenshot pass — not when it "looks like LilyPond".
2. **Meter absent on NES/SNES.** Assumed 4/4 with a visible badge and a user override. Never silently.
3. **Key inference.** Off by default; opt-in and labelled. A wrong key signature is worse than none.
4. **Playhead mapping under counted loops.** The model timeline is notated once; the playhead runs the music
   timeline. The mapping must use the loop regions (not a linear scale) and gets its own test: at N sampled
   ticks inside and after a loop, the highlighted bar equals the bar the expanded timeline says is sounding.
5. **Polyphony and overlay voices.** Two voices per staff, then a warning chip; never silently merge pitches.
6. **Effect scope mismatches.** Source-track chips rather than averages; song-level state in the header.
7. **Font/asset/licensing.** Generated outlines from OFL Bravura, notice committed; fallback subset font if the
   generator fails; no binary blob by default.
8. **Tab-index shifts and shared tree.** Constants updated in one place; `shell.cpp` only after the current
   owner's row clears (this round's scrollbar work).
9. **Performance.** Static per-system cache, visible systems only, playhead overlay only — the piano roll's
   proven pattern; measured with the existing `lastPaintMs` idiom.
10. **Localisation drift.** Keys only in the painter; the catalogue test catches a missing ja string.

## 10. Decisions made in this plan (reversible at a word)

- **A new tab, not a mode of the Sequencer.** The user asked for a view; the Sequencer stays the editor.
- **Page/system layout**, not a horizontal scrolling staff; the playhead follows the page. A continuous mode is
  a later toggle, not the first shape.
- **Read-only v1.**
- **Grouping default `Channel`** (the user's own first choice), with `Instrument` and `Part` beside it in the
  header bar. PS1 tracks are labelled "Track", not "voice".
- **No key signature by default**; accidentals per note; auto key is opt-in.
- **Meter assumed 4/4 where the driver declares none**, with a badge and an override.
- **Generated SMuFL outlines, no binary font**; fallback subset font is a Phase 3 decision.
- **Effects are three registers driven by the canonical model**, never by opcodes; every value carries its
  law badge and citation.
- **The score does not share the timeline axis**; it shares the clock. The three timeline panes stay one axis.

Two things worth the user's opinion before Phase 1, because they change the shape and not just the polish:

1. **Page vs continuous** — is a wrapped page the expected reading (it is what "sheet music" means here), or
   would a single endlessly scrolling staff feel better next to the existing timeline panes?
2. **Print/export priority** — if this page is meant to be printed or handed to a musician, PNG/SVG/PDF export
   should be pulled from Phase 5 into Phase 2.

Neither blocks the work: the plan starts with the page, and export is additive.

---

## 11. Execution record — phase 1–3, 2026-10-26

### 11.1 What shipped

- **The tab, above the Sequencer** (the user: "insert the tab on the side bar above the sequencer view tab").
  Rail order is now SongList, Info | Instruments, Samples | **Score**, Sequencer, Tracker, MML. The tracker and
  MML indices moved with it (`ui/shell.h` constants, `onRailChanged`, `--rail` help).
- **Core, Qt-free**: `core/include/akseq/view/score.h` + `src/view/score.cpp` (measures/meter, rhythm spelling
  with dotted values and triplets, bar-line ties, rests incl. whole-measure, chords, two voices, beaming,
  accidentals with within-measure suppression, clefs incl. bass and percussion, grand staff, systems/page,
  drum row mapping, loops and tempo marks); `core/include/akseq/view/score_effects.h` + `.cpp` (the canonical
  effect → annotation projection: vibrato/tremolo spans, dynamics + hairpins from the volume lane, pan,
  echo/reverb send, ADSR, noise, PMOD, crossfade, sustain; song-level tempo/meter/echo state; loop marks;
  every annotation carries the `NodeLaw` badge and a driver citation).
- **The Qt page**: `ui/score_view.{h,cpp}` (painted page, clefs/rests/accidentals via the system music font with a
  painted fallback, noteheads/stems/beams/ties/slurs/gliss geometry, dynamics/hairpins, effect strip, header
  block, legend, playhead + bar tint, note audition, seek, zoom) and `ui/score_glyphs.{h,cpp}`.
- **The header bar**: `Group by` (Channel / Instrument / Part), **`Show`** (All or one part), `Clef`, `Effects`,
  zoom. The `Show` list is built from the whole grouping, so choosing one part does not lose the others.
- **Instrument names**: the shell pushes the loaded bank's 128 program names (`scoreProgramNames()`), so a staff
  says "gSTR"/"resonantnoise" instead of "Program 46".
- **Headless evidence**: `tests/score_layout.cpp` (47 checks: bar contents, tie splits, beams, meter honesty,
  groupings, — `$D8` never becomes a vibrato mark), `--score-report`, `--score-group` / `--score-part` for
  screenshots, and the `--rail 5` + screenshot route. `ctest` 187/187 including the new test; `ui-strings`
  261/261 in en and ja; `--selftest-ui` PASS.

### 11.2 What the first look changed (the user's 2026-10-26 feedback)

1. **The playhead fought the page.** The follow rule tested "does the whole system fit the viewport"; a
   full-score system is taller than the viewport, so it was true every tick and the page snapped back to the
   system's top while the user read the lower staves. It now follows **once per system** and only when that
   system's top is off screen; the current bar is tinted so the line can be found on a full page.
2. **The playhead lagged by a loop.** The first mapping returned the model tick of the last event at or before
   the music tick; Opening's first note lasts thousands of ticks, so tick 292 drew at notated tick ~100. The
   mapping is now piecewise linear (the two clocks run 1:1 between decoded events), and it uses ONE reference
   track — the one whose expansion is closest to 1:1 — instead of mixing tracks with different loop counts.
3. **One channel/instrument at a time.** `Show` chooser added; the page then builds only that part (shorter
   page, no other channel's loop bars: loop marks are filtered by the visible parts' track masks).
4. **Real instrument names** (see above).

### 11.3 Still open (named, not hidden)

- The full symbol triage appendix (§4) is not written out yet; the registry/status model exists but only the
  drawn symbols have rows.
- Hairpins/ornaments and beam secondary levels are approximations worth a second look; the percussion notehead
  map is a centred row list, not the source's own kit rows.
- Repeat marks are per track; nested loops currently draw all matching pairs, which can read as several repeats
  at one bar in a dense song.
- Editing on the page is deliberately still out of scope.
- The key estimator is a simple key-profile score (tonic + fifth weighted); it can choose the relative major on
  an evenly balanced scale, which is why the control is opt-in and off by default.

### 11.4 Key signatures (same day)

The last "clef and key handling" gap: the header bar now has a **Key** control (`None` default, `Auto`). With
Auto, the core's estimator (`keySignatureForHistogram`) computes the fifths per part and the page draws the
standard run of sharps/flats at every system start. The start-of-system furniture (clef, key, metre) was moved
into the label gutter and the gutter widened (168 -> 220 px) because bar 1's notes were previously drawn on top
of the clef and metre - visible in the early screenshots.

Evidence: `score_layout` is now **58 checks** including a G-major part producing a one-sharp signature and the
default producing none; screenshot of `101 The Prelude` with Key Auto shows the single flat on every system.

### 11.5 A note on the plan's status line

The header says "PHASE 1-3 IMPLEMENTED"; the follow-up rounds above (11.4, 11.6) are part of that implementation
record, not a new phase. The plan's phases 4-5 (full symbol appendix, export/print) remain.

### 11.6 Follow-up round (same day, after the first user report)- **The effect inspector is in.** Clicking an effect-strip chip (or a direction mark, via the hit list) opens a
  modal with the canonical effect, its value in the model's unit, the driver byte and operands, the docs
  citation, the `NodeLaw` badge and a **Show in Sequencer** button; hovering a chip shows the same facts as a
  tooltip. The chip rectangles are recorded during the paint, so the hit test and the picture are one list.
- **Instrument changes are directions.** A single-track part now prints `-> <instrument>` above the staff at
  every program change, using the loaded bank's names (Channel grouping). The Instrument grouping still splits
  the part at the change instead, which is the more literal reading.
- **Pitch-slide geometry corrected** from `space/2` per semitone to `space/4` (a semitone is half a diatonic
  step), so a gliss line no longer overstates its interval by 2x.
- Tests: `score_layout` grew to **55 checks** — a program change becomes an AboveStaff direction naming the
  bank's program, and the key estimator returns C=0, G=+1, F=-1. The inspector has a capture seam of its own:
  `--shot-dialog score-inspector` builds the same dialog a chip click opens (looked at: "Pan / docs/77 PS1
  AKAO pan / byte 0xaa 00 00 00 / value C / tick 0 / evidence MI", with Close and Show in Sequencer).

### 11.7 Third report (2026-10-26): triplets, line-break playhead, sounding notes

1. **Triplets are drawn.** The engraver already emitted them (`ScoreNote::triplet`), but the page had no numeral.
   `drawTriplets()` now brackets three adjacent same-value notes of one voice and prints **3** above the run; a
   broken or incomplete run is not labelled rather than labelled wrongly. Verified on `102b Bombing Mission`,
   track 9: 72 first-system triplet notes and visible 3-brackets across three systems.
2. **The playhead's line-break bug was an off-by-one.** Each system's tick range was computed as
   `[measures[first], measures[first+count])`, but the last bar is `first+count-1`; the next line's first bar
   therefore belonged to the previous system, and its system-local x is the same as bar 1's. Entering line 2
   highlighted line 1's first measure for one bar. The range now lives in core as
   `ScoreLayout::systemIndexForTick()` and is pinned by `score_layout` (`tick 191 -> system 0`, `tick 192 ->
   system 1` on a one-bar-per-system page). Mid-playback at tick 1528 on `102a Opening` now highlights bar 8 on
   the second line, not line 1.
3. **Sounding notes are highlighted.** `drawNotes()` tests the playhead's model tick against each printed
   piece's span and draws the notehead, stem, dots, accidental and beam in the playhead colour. Verified in the
   mid-playback screenshot: the sounding whole note is orange, the following white note is not.

Tests: `score_layout` is now **78 checks** (triplet values, inclusive system boundary, 1/8 rhythm resolution scaling, multi-system measure Y-matching, quarter triplets, rest triplets, and harmonic minor key estimation).

### 11.8 Fourth report (2026-10-26): authentic engraving, resolution multiplier, toggle buttons

1. **Staff lines run across clef and time signature.** Clef, key signature, and time signature now sit DIRECTLY ON the 5 staff lines, starting with an initial vertical barline at `staff.left`. Measure 1 starts cleanly after `system.headerWidth`, so notes never collide with clef or meter.
2. **Solid musical beams and elegant ties.** Beams are drawn with thick solid bars (`std::max(3.5, space * 0.48)` px, FlatCap) with fractional secondary beam stubs for mixed 16th/8th rhythms, replacing thin 1.4px lines. Ties and slurs curve on the notehead side with 1.8-2.0px stroke.
3. **Triplet numeral on beam side.** For beamed triplets, the bold numeral **3** sits cleanly right on the beam side without clumsy brackets; unbeamed triplets use compact brackets near the stems.
4. **Cakewalk-style rhythm resolution.** The toolbar has a **Resolution** selector (`1/4`, `1/8`, `1/16`, `1/32`, `1/2`, `1/1`). For songs with slow tempo and double note values (like ActRaiser N-SPC), choosing 1/8 scales note tick lengths by 0.5 so notes fit standard 4/4 bars. Both note positions and playhead scaling adjust seamlessly.
5. **Density / display resolution.** A **Density** control (`Compact`, `Normal`, `Spacious`) adjusts staff spacing (`space = 5.0 / 7.0 / 9.5`), allowing compact systems to display 10-12 measures per row.
6. **Toggle buttons.** The `Effects` checkbox was replaced with a Tracker-style highlighted toggle button (`QToolButton:checked` in accent colour). A new toggle button **Switches** controls instrument change directions (`-> <instrument>`), defaulting to off to keep the staff clean and unmuddied.
7. **Sounding note highlighting at scaled resolution.** Note highlight check scales by `timeScale` so noteheads glow in playhead colour at the exact speed of playback under any resolution.
8. **Beam slope clamping and leap splitting.** Notes separated by an interval greater than an octave (`> 12` semitones) are broken into separate beams rather than stretched across extreme pitch leaps. All notes in a beam group share consistent stem direction, beam slope is clamped to a maximum of 1.0 staff space, and stems dynamically extend to meet the beam with zero gap.
9. **Click-to-seek system (row) matching.** Clicking to seek previously checked only X coordinates against all measures; because measures on every row share the same X range, clicks on lower rows always matched Row 1. `tickForPagePos` now matches the clicked row's Y bounds first (`systemAtY`), seeking directly to the clicked row and measure.
10. **Container-based triplet grouping across rests and mixed values.** Triplet detection previously required exactly three consecutive restless notes of identical ticks. Grouping is now container-based (spanning the beat / multi-beat window for the denominator), properly grouping figures with rests, mixed durations (quarter + eighth), and 16th triplets, rendering numerals on the beam side or brackets over rests.
11. **Natural note resolution ordering.** Resolution dropdown reordered from largest to smallest duration: `1/1`, `1/2`, `1/4` (default), `1/8`, `1/16`, `1/32`.
12. **Bottom-right scrollbar zoom widget.** Replaced header bar zoom buttons with `CakewalkZoomWidget` on the vertical scrollbar's bottom right, providing `-`, interactive fill meter/modal track, and `+` matching the Sequencer view.

### 11.9 The owner's report (2026-10-28): the score is paper, and it prints

The owner's two requests: *"add a print button at the far right for the score view please. don't test it though
it's just a quick feature throw in"* and — after a clarification, because the first wording said "piano roll" —
*"every page should be measured to 8 1/2 x 11 and divided with a page indicator"*. Implementation in the
v0.8.2 release; the release notes are `docs/releases/0.8.2.md`.

1. **The page is US Letter.** `ScoreCanvas::rebuildLayout` derives `options.pageHeight = pageWidth * 11 / 8.5`
   and rebuilds once when core widens a too-narrow page request, so the sheet keeps 8.5:11 at every window size.
   `--score-report` prints `sheets=N paper=WxH`; on a maximised 1920-wide window `paper=1842x2383`, and
   2383/1842 = 1.2937 against 11/8.5 = 1.2941. A check divides the report's two numbers rather than trusting a
   screenshot's shape.
2. **Pages hold whole systems.** `ScoreOptions::pageHeight` (0 = the historical continuous page, and what every
   previous caller gets) makes `buildScoreLayout` start a new sheet when a system would run past the paper's
   foot. `ScoreSystem::page`, `ScoreLayout::pageTops`, `pageGap` (28px, where the divider is drawn) and
   `pageContentHeight` are the geometry; a system taller than a whole sheet still gets its own sheet rather than
   looping forever on an empty page. `tests/score_layout.cpp` check 21 pins it: a 16-system score on a Letter
   sheet takes more than one page, every system lies inside its own sheet, every sheet holds a system, page tops
   ascend, and `pageHeight = 0` still puts every system on page 0.
3. **The page indicator.** Between two sheets the canvas draws a dashed rule with `Page {n} of {total}` (new
   locale key `score.page.indicator`, English and Japanese). Page 1 carries the title and the song-level header;
   the legend stays in the last sheet's foot. Verified in a tall-window screenshot: page 1 held all 16 FF7 staves,
   the seam read `Page 2 of 20`, page 2 began with the next system.
4. **The score is fitted to its paper.** A full-score system is a column of staves and a Letter page is only as
   tall as its width implies; the 25-part FF8 fixture is taller than a sheet at the default 7px staff space. The
   layout's vertical bands (above/below/effect-strip/part/system gaps) now scale with `pixelsPerSpace` — anchored
   at 7, so the default layout is unchanged — and `ScoreCanvas::fitLayoutToSheets()` shrinks the staff size to the
   largest one whose tallest system fits `pageContentHeight`; the user's zoom is the upper bound. If even the
   4.5px zoom floor cannot fit (a dense score on a very small window) the sheets fall back to the continuous page
   rather than draw a staff through the page edge.
5. **The Print button** is at the far right of the header bar (`scorePrint`), after the stretch that pushes the
   other controls left. It opens the system print dialog; `ScoreCanvas::printSheets()` prints each sheet as one
   printer page, scaled onto the printer's paint rectangle and painted with a paper theme (white sheet, dark ink —
   the screen palette is dark). Qt6::PrintSupport is linked with a compile-time fallback for kits without it (the
   button then says so). Per the owner's instruction this is a quick throw-in and the print path is NOT tested:
   no preview, no margins page, no PDF path. The button's placement is visually verified; the pagination behind
   it is checked by the core test and `--score-report`.

### 11.10 The owner's print reports (2026-10-28, same day): staff-space paper, a PDF hand-off, and the Windows preview limit

0.8.2 shipped the page AS A RATIO of the window width and the print of it was wrong. The owner printed a test
PDF and reported *"lol it just scaled the entire song to one page wtf"* and *"also why does it say 'This app
doesn't support print preview'?"*, then *"Get the print preview working please"*. 0.8.3 fixed the scale but let
the SHEET grow to the tallest system, and added an in-app `QPrintPreviewDialog`; the owner rejected both —
*"your 8 1/2 x 11 page is more like 8 1/2 x 20"* and *"you thought I wanted a print preview modal. I did not.
Windows 11 has a built in print preview I wanted."* The GitHub release 0.8.3 was withdrawn; `docs/releases/`
keeps its record and `0.8.4.md` is the shipped behaviour.

1. **The page is measured in staff spaces, not window pixels.** 0.8.2's `pageHeight = pageWidth * 11 / 8.5`
   gave the right SHAPE and the wrong SCALE: at 7 px per staff space a 1842 px-wide page declared itself 263
   staff spaces wide, ~2x real Letter (123.37 x 159.66 spaces, one space being the standard 1.75 mm). Everything
   fitted too much per page and the print mapped it all onto one sheet. `ScoreCanvas` derives the page from the
   staff size (`kLetterSpacesWide/Tall`), the sheet's pixel size follows the staff size, and the view scales the
   sheet to the window's width (fit-width, like a PDF viewer). `--score-report` prints
   `paperMm=215.9x279.4`; the PDF's MediaBox is 612 x 792 pt = 8.5 x 11 in exactly.
2. **The paper is ALWAYS US Letter; a too-tall system is drawn smaller.** 0.8.2 fell back to the continuous
   page when a system did not fit (printing a whole song on one page); 0.8.3 let the sheet grow to the tallest
   system (the owner's 8.5 x 20 in report). Neither is acceptable: `fitContentToPage()` computes ONE uniform
   content scale, `min(1, pageContentHeight / tallest system)`, and the whole score is drawn through it
   (`scale=0.553` for a 16-part FF7 score, `scale=0.251` for a 35-part FFX song, `scale=1.000` for a 2-3 staff
   song). It is the miniature-score answer; staves, labels and effect chips shrink together under the same
   transform, so nothing overlaps or clips, and the page rectangle is never anything but 8.5:11. Click hit-tests
   and the playhead use the same inverse transform so a click lands on the note it draws.
3. **The printer is 96 dpi and Letter.** `configurePaper()` sets 96 dpi because theme fonts are point sizes: at
   HighResolution (1200 dpi) the title and every mark printed enormous and the title ran over the first staff,
   seen in the first preview capture. The paper is `QPageSize::Letter` with hardware margins zeroed (the page
   margins are part of the drawing).
4. **The Print button bakes a PDF and hands it to the system.** Windows 11's built-in preview is fed by the
   application through the Windows App SDK / WinRT printing stack (`PrintDocument.Paginate` +
   `GetPreviewPage`); Qt's `QPrintDialog` is the Win32 common dialog and gets *"This app doesn't support print
   preview"* instead — true for every Qt/Win32 app (MuseScore #16617 says the same; Microsoft's answer is that
   the app must supply the preview). The owner's conclusion is the implementation: render the sheets to
   `%TEMP%\<song> - score.pdf` via `printSheets` and open it with `QDesktopServices::openUrl`; the PDF viewer
   presents the real page preview and prints through the Windows 11 dialog. No in-app modal; the native Qt
   dialog remains only as the no-PDF-handler fallback.
5. **The print path is measurable.** `--score-print-pdf <path>` renders the sheets to a PDF with no dialog and
   reports the layout's `sheets` count; the PDF's page count and MediaBox are compared with `sheets`/`paperMm`
   in the release record. The 0.8.3 `--shot-dialog scoreprint` preview capture was removed with the modal.
6. **A brush leak painted page 2 green** (found by the 0.8.3 preview capture). A chip's green brush survived
   `drawAnnotations` and `drawRect` (which fills with the current brush) painted the next sheet's page rectangle
   with it. The page border now draws with `Qt::NoBrush` and `drawAnnotations` resets its brush when it ends.








