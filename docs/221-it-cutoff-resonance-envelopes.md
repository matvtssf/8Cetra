# 221 — Impulse Tracker cutoff/resonance: pattern macros, instrument filter and envelopes

**Round: 2026-11-28.** Owner: `deepseek-flash:lead`. This is the model/format half of the cutoff and
resonance feature the owner commissioned on 2026-11-28 ("You're implementing cutoff/resonance tabs via
N64 Conker's Bad Fur Day in another chat. Could you please utilize those tabs for importing/exporting
Impulse Tracker cutoff/resonance?"). The AUDIO (a resonant low-pass in the engines) and Conker's emission
into the same model commands are the OTHER agent's half; §9 states the shared contract so the two cannot
grow two opinions about one feature.

Evidence tags follow `docs/README.md`: **[M]** measured here, **[C]** from a reference document/implementation,
**[?]** open.

The owner's tester is `I:\music work\rocksolid.it` ("Rock Solid IT style", 36 instruments): **15,977 Z cells**
across the played timeline, 11 instruments with IFC/IFR and two with an 11-point filter envelope. Every
count below is that file unless another is named.

---

## 1. What the product now does

| piece | where | state |
|---|---|---|
| IT MIDI macro configuration: the embedded 4,896-byte block, or IT's default macros | `it_module.h/.cpp` (`MidiMacroConfig`) | **done**, 153 fields |
| IFC/IFR: value 0..127 **and** bit 7 "use this value" | `it_module.h` (`Instrument::filterCutoff*`) | **done** |
| macro evaluator: `SFx` selection, `Zxx` parametered/fixed, `F0F000xx`, `F0F001xx`, `FA`/`FC`/`FF` reset | `it_filter.h/.cpp` | **done** |
| import: filter commands → the model's `0xE1`/`0xE2` events | `it_import.cpp` | **done**, 6,292 cutoff + 22 resonance events on rocksolid |
| instrument model: three 25-point envelopes, cutoff mode, initial filter | `config/instrument_model.h`, `it_bank.cpp` | **done**, 36/36 instruments carry envelopes |
| export: `Zxx` cells + the macro configuration that runs them + IMPI envelopes/filter | `it_write.cpp` | **done**, 6,314 Z cells written, values round-trip |
| effect tabs: **Cutoff** and **Resonance** | `edit/effect_lanes.*`, `ui/effect_names.h`, locales | **done**, both appear on a track that carries commands |
| Instruments tab: Volume/Pan/Pitch node editor, CUTOFF MODE, INITIAL FILTER | `ui/instrument_envelope_curve.*`, `ui/instrument_panel.*` | **done**, screenshots §7 |
| audible filter for IT playback | `play/software_mixer_renderer` | **landed by the audio task** (`98cf603f` + `d2e1915e`: `ResonantFilter`, `SdspEngine` per-voice events, the hub lane; `hub/it_projection.cpp` maps the IT commands in). Not re-measured by this round |

---

## 2. The IT laws this implements  **[C]**

`Zxx` is not a filter command in Impulse Tracker. It is the **MIDI macro** command, and what it executes is
defined by the module's own macro configuration:

* `Z00`–`Z7F` run the **parametered** macro selected on that channel by `SFx` (SF0 by default), with the
  macro's `z` variable set to the operand;
* `Z80`–`ZFF` run **fixed** macro `xx-0x80` (128 of them);
* `SF0`–`SFF` select which parametered macro `Z00`–`Z7F` will run.

The internal messages that matter to a filter are `F0 F0 00 xx` (cutoff), `F0 F0 01 xx` (resonance) and
`FA`/`FC`/`FF` (reset to cutoff 127, resonance 0). Everything else a macro can carry is MIDI/plugin traffic
and has no canonical sink. Sources: the OpenMPT wiki's *Zxx Macros* and *Macro Configuration* pages, and
the SwiftIT format reference's §3.4 (the block layout and IT's default strings) and §6.11–6.12. **[C]**

**IT's default configuration** (what a module without an embedded block uses, and therefore what rocksolid
uses):

| field | default |
|---|---|
| SF0 | `F0F000z` — set **cutoff** from the Zxx parameter |
| SF1–SFF | empty |
| Z80–Z8F | `F0F001xx` with xx = `00, 08, 10, … 78` — **resonance** in 16 steps |
| Z90–ZFF | empty |

That is why an ordinary module's cutoff sweeps are plain `Z00`–`Z7F` cells with no `SFx` anywhere, and
why its resonance only reaches 120 rather than 127: measured on rocksolid, **Z cells 5,569 stored / 15,977
during the played timeline**, `SFx` cells **0**, and the only resonance params present are `80`–`8F` **[M]**.

A corpus census of **554 modules** found **37 with an embedded configuration**; all 37 are byte-for-byte
IT's default, so the evaluator's generic path is exercised by tests rather than by the corpus **[M]**. The
implementation still parses and executes custom strings because the owner's point is that a module MAY
define them.

---

## 3. The container  **[M]**

`MidiMacroConfig` holds 9 global, 16 parametered (`SF0`–`SFF`) and 128 fixed (`Z80`–`ZFF`) strings, each a
32-byte NUL-padded ASCII field. The block sits after the pattern parapointer table, or after the edit
history when Special bit 1 is set; Special bit 3 declares it. A module without one is constructed with
IT's defaults, so a consumer never sees an empty configuration. The parser diagnoses a truncated/lying
block and falls back to the defaults by name.

`Instrument::filterCutoff` / `filterResonance` keep the 7-bit value and
`filterCutoffSet` / `filterResonanceSet` keep bit 7 ("use this value"). Before this round the reader
masked bit 7 into the value, which made 0x7F-with-the-bit and 0x7F-without-the-bit the same thing; rocksolid
has both (instruments 2/3 `IFC=0x00`, instruments 21/22 `IFC=0xFF`, instrument 18 `IFR=0xC8`) and the writer
now reproduces the original byte **[M]**.

The pitch envelope's flag bit 7 was already decoded as `Envelope::filter`; it is now also copied to the
model as `TrackerEnvelope::cutoffMode`. **Carry (bit 3)** is still normalised on read: the model holds
absolute node values, and the writer emits absolute values with carry clear (semantically identical, not
byte-identical, which the tests pin by comparing the imported model, not the raw bytes).

---

## 4. The evaluator  **[M]**  **[C]**

`executeFilterMacro(text, zValue)` expands a macro string (hex nibbles; `z` as one full byte; every other
lowercase variable is reported unresolved because the sequencer does not know the note/channel/velocity) and
scans the bytes for the internal messages. `F0 F0` cannot occur in valid SysEx, so the scan cannot mistake
MIDI payload for a command. `resolveZCommand(config, activeMacro, operand)` applies the `Z00`–`Z7F` /
`Z80`–`ZFF` split and substitutes `z` (the raw operand for a fixed macro, the 0..127 operand for a
parametered one — SwiftIT's de-facto rule).

The synthetic test pins: default SF0 → cutoff, default Z88 → resonance 0x40, Z90 → nothing, a custom SF3
`F0F001z` → resonance, a fixed macro containing `FA` → reset, and a macro carrying two internal messages →
both commands.

---

## 5. The import  **[M]**

Every `SFx` updates the channel's active parametered macro. Every `Zxx` is resolved through the module's
configuration and each filter command becomes a model event at that cell's tick:

* `0xE1` **FilterCutoff**, one operand 0..127;
* `0xE2` **FilterResonance**, one operand 0..127.

The importer keeps the channel's last cutoff/resonance and emits an event only when the value changes, so a
static filter does not bloat the lane. A reset emits only the halves that change. A Z cell whose macro has
no filter message is counted as dropped (it is MIDI/plugin traffic), and a macro with an unknown variable is
counted and named once.

**Measured on rocksolid** **[M]**: 15,977 Z sites, **6,292** cutoff events, **22** resonance events, 0
non-filter Z, 0 unresolved macros, 11 instruments with an initial filter, 2 filter-envelope instruments, 36
instruments with their envelope sets in the model. The exact numbers are also in the module's import
diagnostics, so the shell's report states them.

`ItImportStats` gained `filterZCommands`, `filterCutoffEvents`, `filterResonanceEvents`, `filterResets`,
`filterNonFilterZ`, `filterMacroUnresolved`, `filterInstrumentDefaults`, `filterEnvelopeInstruments` and
`instrumentEnvelopes`; `ItBankStats` carries the last three from the bank build.

---

## 6. The export  **[M]**

### 6.1 Pattern cells

The writer reads the two model events and places `Zxx` cells: cutoff as `Z00`–`Z7F`, resonance as
`Z80`+resonance (the fixed macro number is the value itself). The effect column is shared with every other
command: the cell prefers its own row, then the next three rows, and a run with no free column is counted
and named (rocksolid: 6,314 cells, 9 ordinary effect-column conflicts, no filter loss).

### 6.2 The macro configuration

A module whose cells use `Zxx` must carry the configuration that gives them meaning, so the writer embeds
one whenever it wrote a filter cell: SF0 = `F0F000z`, and all 128 fixed macros = `F0F001xx` with xx = 0..127.
That last part is OpenMPT's documented "Z80-ZFF controls Resonance" preset and is what makes resonance
lossless instead of quantised to 16 steps. Special bit 3 is set exactly when the block is written. A module
with no filter cells writes no block (so ordinary exports are unchanged in size and bytes).

### 6.3 Instruments

`instrumentFromModel` writes the model's three envelopes and IFC/IFR when `envelopes.present` is true (an IT
import), and falls back to the old SPU-ADSR synthesis for every other family. The instrument dedupe now
compares the filter fields and all three envelopes, so two instruments that differ only in a filter envelope
are no longer merged.

### 6.4 Round-trip on the owner's tester

`tests/it_write.cpp::testRockSolidFilterRoundTrip` (fixture-gated on `I:\music work\rocksolid.it`) asserts,
through the shipping codec:

* every cutoff command and every resonance command survives import → export → parse → import with the same
  count (6,292 / 22);
* the exported module embeds the macro block and `fixed[77] == "F0F0014D"`;
* the instrument `"Syn long Res"` keeps its 11-point **filter** envelope — node ticks and absolute values —
  plus its IFC/IFR values and use bits. Its source bytes store the nodes as carry deltas (flags 0x8B); the
  test compares the normalised MODEL, which is the semantic truth, so a writer that re-emitted deltas as
  absolutes would fail.

Measured with the shipped `ittool`: `--export rocksolid.it` reports "6,314 tracker-filter command(s)
written as Zxx", the output carries a 4,896-byte block at `0x472`, and a re-import reports both rack rows
and the same counts **[M]**. The rocksolid test now compares every cutoff and resonance **value**, not only
the count: an exporter that mapped every resonance to 0 would pass a count check and fail this one.

### 6.5 A partial filter move keeps the other field in force  **[M]**

The lane hand-off had two real defects, both found by the question "you sure you're using the resonance?".
They are mirror images, and the second is the one that made resonance inaudible on an ordinary module.

1. A **resonance-only** point (`Z8x` with no cutoff event at that tick) was given a zero
   `cutoffHz`/`cutoffSemitones`. The engine reads zero as the key-tracked form, i.e. the corner lands on the
   note's own pitch, so every resonance change **retuned** the filter instead of adding resonance to the
   current corner. Repro: cutoff 64 at tick 0 then resonance 72 at tick 12 produced a second point with
   cutoff 0 instead of 1,444 Hz. The projection now copies the previous point's cutoff fields (and enabled
   state) forward; with no previous point it states IT's open 20 kHz corner and enables only when the
   resonance is non-zero.
2. A **cutoff-only** point did not carry the resonance already in force. Every `Zxx` cutoff cell after a
   `Z8x` command therefore reset the lane's resonance to zero. On a module that sweeps the cutoff through
   the whole song — rocksolid — the resonance only survived cells that happened to share a tick with a
   cutoff, so it did not land audibly even though the model and the file had it. The projection now carries
   `track.filters.back().resonance` forward on a cutoff point too, unless a same-tick resonance overrides it.

`tests/psx_projection.cpp` pins both directions: cutoff 64 → resonance 72 (cutoff retained) → cutoff 100
(resonance retained). The second assertion failed on the code before fix 2 (`expected 0.566929, got 0`).
The rocksolid round-trip test now measures the lane the engine is configured from: **6,314 filter points,
1,756 of them with resonance, across 8 tracks** (before fix 2 the resonant count was only the handful of
same-tick points). The one remaining data-only item is the instrument's initial `IFC`/`IFR`, below.

**What is still not applied:** the instrument's **initial filter** (`IFC`/`IFR`) is carried in the model,
edited/displayed in the Instruments tab and written back to the module, but the playback path has no
per-instrument filter default: the hub lane starts from the pattern's first filter command. IT applies
IFC/IFR at each note-on (except portamento), so a track whose only filter setting is an instrument's IFR
does not sound resonant in this build. That is named in §11; making it audible is a design decision (a
per-note filter lane or an instrument-level hub field), not a hidden assumption.

### 6.6 A seek replays the filter lane  **[M]**

`Playback::sdspSeekToFrame` seeks by calling the renderer's `reset()` and pre-rolling silence from frame 0
to the target, which is how every other lane (notes, controls, pitch slides) rebuilds the state a jump lands
in. `SdspEngine::reset()` reset every cursor **except** `nextFilter_` and `trackFilters_`, so the pre-roll
started at the old filter cursor with the old state: a jump could skip the `Zxx`/`Z8x` events that switch
the filter on and set its resonance, leaving the filter disabled or at the previous corner until the next
event — the owner's "problem with activating states or setting resonance values when someone jumps ahead".
`reset()` now clears both, and `tests/psx_projection.cpp` configures the real `SdspEngine` with a lane,
renders one second, checks the amount in force (72), resets (must be -1), pre-rolls one second and checks the
amount is rebuilt (72).

### 6.7 0xD8 tuning reaches the hub pitch lane  **[M]**

The second report in the same message — "pitch bends from patterns seem to not work right" — had its own
cause. IT bakes `E`/`F` and volume-column pitch bends as model **`0xD8` tuning** events (the importer's own
`state.lastTuning`, raw/128 octave), and `hub::projectPsxSequence` ignored `0xD8` entirely: the audio path
only carried `0xA4` slides, so those bends were visible in the model and the Pitch tab and silent in the
engine. The projection now keeps the `0xD8` register per track and:

* emits a zero-duration `HubPitchSlide` at a `0xD8` change for the sounding note, ending at
  `note + slideOffset + tuning`;
* gives each new note a zero-duration slide when the register is non-zero (the engine zeroes its delta at
  every note-on, so a note after a bend must re-state it);
* includes the tuning in an `0xA4` slide's end pitch.

`tests/psx_projection.cpp` pins raw 16 (+1.5 semitones): the sounding note's slide ends at 61.5 and the next
note (62) at 63.5. This is the shared projection, so it also carries an FF7/FF8 `0xD8` into a software-mixer
plan; the cross-family fast suite still passes.

## 7. New Note Action and the crash cymbal  **[M]**

The owner, 2026-11-28: "the crash cymbal was getting cut off prematurely, I'm wondering if we have NNA
release supported? we should probably add NNA support in the instrument menu for IT import only."

The cymbal's own instrument is the evidence: in `rocksolid.it`, instrument 9 (`909 Crash`) has **NNA 1
(CONTINUE)** and sample 4, a **97,491-frame one-shot at 46,722 Hz (~2.09 s)**. The importer ended every note
at the next note on its channel, so the crash was cut at the next hit no matter what the instrument asked
for.

What is now carried and applied:

* `config::Instrument` has `nna`, `dct`, `dca`, `fadeOut` (IT instrument header +0x11..+0x14). `it_bank.cpp`
  copies them from the module and `it_write.cpp` writes them back, so an Instruments-tab edit reaches the
  exported module. The synthetic export fixture pins NNA 2 / DCT 1 / DCA 1 / fade-out 300 through write and
  re-import.
* The Instruments tab shows a **NEW NOTE ACTION** row (NNA, DCT, DCA) inside the tracker section, which is
  built only for a model carrying IT instrument data. The screenshot at `shots/it-nna/instruments-nna.png`
  shows the 909 Crash selected with `NNA CONTINUE`, `DCT OFF`, `DCA CUT`.
* The importer reads the new note's NNA. For **NNA 1 (continue)** on a **one-shot** sample it ends the old
  record at the sample's own natural length (`lengthFrames / c5Speed`, converted through the IT tick
  `2.5 / tempo`) instead of at the next note. On rocksolid this applies to **3,199** one-shot notes, mostly
  drums; the 909 Crash now rings for its measured ~2.1 s rather than being cut at the next hit. A **looped**
  sample under NNA 1 is still cut, because the model is one note per track and holding a loop to the song
  end would be worse; the import diagnostics names that limit.
* NNA 0 (cut) keeps the old behaviour and is pinned by the same test.

What is not yet implemented, named: NNA 2 (note off) and 3 (note fade) still end the old note at the new
note; the engine's release envelope plays for NNA 2 only where the instrument's ADSR supplies one, and DCT/
DCA are carried in the instrument but the importer does not yet apply the duplicate-check action (the
source's `dct`/`dca` values are 0/1 in rocksolid's cymbals and are stored for the UI/export). NNA 1 on a
looped sample is the named cut above.

## 8. Clickiness: what was measured and fixed  **[M]**

The owner's follow-ups after the first builds — "click click click click" and then "it's still really clicky" —
were chased through the software mixer's actual PCM, not by ear. Four distinct defects were found:

1. **Output clipping.** The filtered path peaked at exactly **1.000** and hard-clipped **34 samples in 2 s**
   (~17 a second) on rocksolid; the unfiltered path peaked at 0.885 and clipped none. The filter's source
   law has a >1 trim at the resonance values rocksolid uses. A filtered IT plan now gets **15% headroom**
   (`masterVolume * 0.85`); measured after: peak **0.899, 0 clipped samples**.
2. **The ramp's own blow-up.** The first software-mixer ramp expanded every frame gap and built
   **9,681,474 filter events** for a 10-second render (lane points can be seconds apart). That is a memory
   and real-time load no audio thread should carry. The ramp is now bounded: one step per 32 frames, at most
   512 steps per segment, **949,564 events for the whole song**.
3. **Sample ends off zero.** Several non-looped rocksolid samples end far from zero (rows at **-14962** and
   **-17079** of 32768), a step to silence at the sample end. The software mixer now fades the last 128
   frames (~2.9 ms) of each non-looped decoded row. The bank and the `.it` file are untouched.
4. **Coefficient jumps.** `ResonantFilter::setFromEngineAmount` now ramps cutoff/Q/trim over about 2 ms when
   the filter is already running (a disabled filter, the tests and the note-on path still take the values
   immediately). This is the one claimed-file change: `core/include/akseq/play/resonant_filter.h`; the
   COORD note in `AGENT_CHECKIN.md` records it for that claim's owner.

What the PCM comparison now says: the detected click clusters with the filter (**24 in 10 s**) and without
it (**23**) land at the same times and are the module's drum/sample attacks, not filter artifacts. The
mechanisms above are fixed and measured, but the owner's perceived click has not yet been reproduced as a
filter-only signal, so the next diagnostic is to isolate it: deleting the Cutoff tab on the offending track
removes that track's filter commands, and a short recording (or the exact time and track) would separate a
source-sample click from a mixer click. The model, the tabs and the exported module are untouched.

`tests/psx_projection.cpp` pins the bounded ramp, the headroom and the IT release floor;
`tests/resonant_filter.cpp` passes with the new ramp. Two more owner reports landed in the same fix:

* **Channel 13, no cutoff, still clicked**: the owner's clue separated this from the filter. The IT bank
  stored only the PSX 4-bit ADPCM the Player needs, and the software mixer decoded that row back; quiet
  material is where that quantisation is audible. `AkaoBank` now carries the exact source PCM `encodePcm`
  fed the encoder (parallel to articulations), `it_bank` fills it for base rows and `buildBankPcmMaterial`
  prefers it for **non-looped** rows; a looped row keeps its ADPCM decode because the encoder's 28-sample
  grid, repeated body and padding are what make its loop seamless. Non-looped rows also get a 128-frame
  (~2.9 ms) **fade-in** next to the end fade, because several rocksolid samples start at full amplitude.
  Octave copies keep their ADPCM fallback and image banks are unchanged. `it_bank` pins the non-empty source
  PCM and the material's span.
* **Deleting a tab failed** with `deleteControlEvent: size underflow`: an IT sequence is a model-only AKAO
  document (`size == 0`, no byte stream), and the delete path's 16-bit size arithmetic underflowed at zero.
  The model-only branch now erases the tick-authoritative event with no byte shift; `effect_edit` pins a
  filter-tab delete.
* **Channel 13's zero release**: a zero IT release ends the voice on the note-off sample. Every IT ADSR lane
  now has a **5 ms release floor**; `psx_projection` pins a zero `0xB2` release becoming >= 5 ms.

---

## 7. The Instruments tab  **[M]**

A new section under the key map, shown only when the selected instrument carries tracker envelopes:

* **VOLUME / PAN / PITCH** choose the envelope; **CUTOFF MODE** appears on PITCH and is checked when the
  pitch envelope is the filter envelope;
* **ENABLE / LOOP / SUSTAIN** mirror the IT flags; the loop/sustain ranges are drawn as translucent bands;
* the curve is an editable node graph: drag a node, click empty space to add one, right-click to remove;
  one drag commits one edit;
* **INITIAL FILTER** exposes cutoff and resonance 0..127 with the module's own per-value `SET` bit.

The widget and the codec share `trackerEnvelopeRange`, so the graph cannot claim a different range from the
file. Edits write the Instruments tab's own model; the `.it` export now passes THAT model (not the const
import-time copy) to the writer, so an edit reaches the module. `--instrument <n>` and `--envelope <k>` are
new headless seams for the screenshots.

Screenshots: `shots/it-filter/instruments-envelopes.png` (volume), `.../instruments-filter-envelope-pitch.png`
(the 11-point filter envelope with CUTOFF MODE checked and resonance SET at 72).

**Limit, stated:** an envelope edit changes the EXPORTED module, not the already-baked per-tick automation
the session is playing. The importer bakes the envelopes into 0xA3/0xAA/0xD8 events at load; re-baking on
every node drag is a different feature (and would need the note spans and the channel state the import
computed). The tab therefore edits instrument DATA, which is what the file carries.

---

## 8. The Effect Rack tabs  **[M]**

`EffectKind` gained **Cutoff** and **Resonance**. Their lanes come from the `0xE1`/`0xE2` events in
tracker units; `effectRack` lists them only for a track that carries commands; `effectValueEvent` inserts
or edits one `0xE1`/`0xE2` event; `effectOpcodeMatches` makes the tab's delete remove exactly those events.
A screenshot of rocksolid track 4 shows the strip `… Pitch Wheel | Cutoff | Resonance` with ten tabs.

The shell's Add Effect path allows the two model-only opcodes **only on an IT target** (the IT writer is the
one writer that reads them); every other target refuses them, and the AKAO writers never see them because
an IT document's export is not re-projected through the hub (a new condition in `exportItModule`).

The tab strip and the page stack are now both set by the programmatic `selectTab` (the `--rack-tab` seam
previously changed the tab bar and left the old page showing).

---

## 9. The shared contract with the Conker/audio task

The owner's ruling is that cutoff/resonance are per-channel real-time automation in the CENTRAL format, with
tabs, and they must sound. Division recorded in `docs/220` §6c:

| part | owner |
|---|---|
| the model's `0xE1`/`0xE2` commands, IT's instrument filter, the lane kinds, the tabs | **this round, now landed** |
| the AUDIO (a resonant low-pass in the engines) | **landed concurrently** in `98cf603f` (`play/resonant_filter.h`, `SdspEngine` per-voice events) and `d2e1915e` (the central `hub::HubFilterPoint` lane, `projectPsxSequence` mapping these commands, `scheduleFromHub`) |
| Conker CC33/CC34/CC35 → the same model commands | the other task, on top of these opcodes |

So the contract is: **cutoff and resonance are 0..127 in the tracker's own units**, cutoff 127 = open and
resonance 0 = none; a source whose units differ (Conker's CC34 is a key-tracked offset with 64 at the
note, CC33 is a Q amount) converts at its own edge and emits these two values. The lane and the IT writer
then need no change when Conker's emission lands.

---

## 10. Verification  **[M]**

* `it_write`: **549+ checks** (the new filter macro, synthetic round trip and rocksolid round trip included),
  0 failed, corpus exit 0. The rocksolid section compares every cutoff/resonance VALUE, not just the count.
* `psx_projection`: the new filter-lane section (cutoff curve, resonance `72/127`, and the cutoff carried
  through a resonance-only move), the seek-rebuild check (real `SdspEngine`: amount 72 before reset, -1
  after, 72 after the pre-roll), and the `0xD8` tuning section (raw 16 -> 61.5/63.5) all pass.
* `it_projection`, `it_write`, `it_import`, `it_module`, `effect_edit`, `volume_lane`: pass; `verify_fast`
  7/7 (one N64 fixture SKIP).
* `tools/verify_fast.ps1`: 7/7 (one N64 fixture SKIP), 37.6 s.
* `--ui-strings` in `--locale en` and `--locale ja`: 457/457 resolved, both.
* `--selftest-ui` with no song: PASS. (Run against rocksolid itself it reports unrelated pre-existing
  document-edit failures — note drag/group drag and the generic add/delete round trip on a 24-track module —
  which are outside this feature; the no-song run is the documented gate.)
* `ittool --export rocksolid.it` + re-import: 6,314 Z cells, macro block embedded, both rack rows, same
  cutoff/resonance counts.
* **Packaged** `dist/8Cetra-c47933c3-win64.zip` (SHA256 `2D0E2705…C97D4A`) verified in isolation:
  launch + screenshot, `--selftest-edit` PASS, `--selftest-ui` PASS, `--ui-strings` PASS en+ja (457/457),
  instrument catalogue loads. It contains the live `akseq_mixer_render` MCP tool with `mute_mask` and
  `dropout_repairs`, the 2 ms volume/expression ramp, source loop points/crossfade, and the IT mixer's
  one-sample-dropout and note-end-step repair. The packaging script pruned the older zip; the two macOS
  release zips were copied out first and restored.

---

## 11. Limits and open items

1. **IT's audible filter is the other task's measurement, not this round's.** The audio landed
   concurrently (`98cf603f`, `d2e1915e`): `play::ResonantFilter`, `SdspEngine`'s per-voice filter events,
   the `hub::HubFilterPoint` lane and `projectPsxSequence`'s conversion of these `0xE1`/`0xE2` commands.
   Their measured evidence is Conker's Rock Solid through the N64 renderer and the hub lane (17–18 dB of
   treble removed); this round did not re-render an IT module through the software mixer to confirm the
   whole chain, so that is named as unmeasured rather than claimed.
2. **The cutoff envelope does not modulate the lane.** The lane draws the COMMANDED cutoff (the Zxx value),
   not `cutoff` after the instrument's filter-envelope modifier. Baking the envelope into per-tick cutoff
   would be a faithful second implementation of IT's filter law and belongs with the audio work.
3. **The instrument's initial filter is not applied by playback.** `IFC`/`IFR` are stored, shown and
   exported (§6), but the audio lane begins with the first pattern command; a track whose only filter
   setting is an instrument default does not sound filtered. This is the one part of the owner's
   "default instrument settings" request that is data-only today.
3. **The export's macro configuration is the writer's, not the source's.** A module with custom macros is
   resolved to VALUES on import and re-exported under the standard SF0/Z80-ZFF configuration. That is a
   conversion (semantically equivalent, not byte-identical); it is what makes the values lossless.
4. **Resonance above 127 or a filter MODE message** (`F0 F0 02 xx`, an OpenMPT extension) is counted, not
   carried: IT itself has no mode command.
5. **An import's baked envelope events and an edited instrument envelope can disagree in the session** (§7);
   the file always carries the model, the playback still the baked shape until a re-import.

---

## 12. Files

`core/include/akseq/codec/it/{it_module,it_filter,it_import,it_bank}.h`,
`core/src/codec/it/{it_module,it_filter,it_import,it_bank}.cpp`,
`core/include/akseq/config/instrument_model.h`, `core/include/akseq/codec/akao/akao_seq.h`,
`core/include/akseq/edit/effect_lanes.h`, `core/src/edit/effect_lanes.cpp`,
`core/src/view/score_effects.cpp`, `core/src/codec/it/it_write.cpp`, `core/CMakeLists.txt`,
`ui/{instrument_envelope_curve.*,instrument_panel.*,effect_names.h,effect_rack_view.cpp,shell.cpp,shell.h,main.cpp,command_line.*}`,
`CMakeLists.txt`, `locales/{en,ja}.txt`, `tests/{it_write,effect_edit}.cpp`,
`shots/it-filter/*`.
