# 114 — Effect-tab coverage audit: every input driver against the effect rack

**Status:** audit complete 2026-10-20 (read-only; only this file was written). This is item 3 of a
three-item round. Item 2 of the same round — landing concurrently with this audit — adds the **ADSR** tab
and folds the **Pan LFO** tab into **Pan**. The audit was made against `HEAD` = `5df7326` plus that
in-flight work; where the two differ it says so.

**The question, in the user's words:** *"Do a quick check for every input driver and see if we're missing
any effect tabs we need."*

**The answer, first.** At `HEAD` the rack was missing **one** effect tab that the audited drivers actually
carry into the model: **ADSR** (the concurrent item is adding it). After that change there is no other
driver-carried, per-track, audio-effective control family without a rack tab. One family has events in the
model but no surface at all — **fine tuning / detune (`0xD8`/`0xD9`)** — and that is a *nice-to-have
annotation in the Pitch tab*, not a new tab. Everything else that looks missing is out of scope for a
stated reason (not an effect, instrument data, baked into note spans, song-level, or the Player ignores it).

---

## 1. Scope and method

### 1.1 The input drivers audited

Fourteen input driver ids are in the tree. Seven are registered input plugins
(`core/src/driver/builtin_inputs.cpp:193-201`: `ff7`, `ff8`, `ff9`, `ff5psx`, `ff1psx`, `ff6psx`,
`ctpsx`); the seven AKAO Nintendo rows (`ff1`, `ff2`, `ff3`, `ff4`, `ff5`, `ff6`, `ct`) are opened through
their own ROM/snapshot paths
(`core/src/codec/nes/nes_hub.cpp`, `core/src/codec/snes/akao_snes_import_driver.cpp`,
`core/src/codec/snes/akao_snes_v1.cpp`, `..._v3.cpp`, `..._v4.cpp`). The registry rows are
`core/include/akseq/config/driver.h:294-443`.

| Group | Ids | AKAO version | Importer |
|---|---|---|---|
| NES | `ff1`, `ff2`, `ff3` | `Nes2A03` | `core/src/codec/nes/nes_ff1/2/3.cpp` → `nes_hub.cpp` → `nes_to_akao.cpp` |
| SNES V1 | `ff4` | `SnesV1` | `core/src/codec/snes/akao_snes_v1.cpp` |
| SNES V3 | `ff5` | `SnesV3` | `akao_snes_v3.cpp` + `akao_snes_v3_convert.cpp` |
| SNES V4 | `ff6` | `SnesV4` | `akao_snes_v4.cpp` + `akao_snes_v4_convert.cpp` |
| SNES V4-CT | `ct` | `SnesV4` | same `v4` pair, CT branches in `akao_snes_v4_convert.cpp` |
| PS1 AKAO | `ff7`, `ff8`, `ff9` | `V1_0`, `V3_1`, `V3_2` | native decode / `akao_ff8_import.cpp` / `akao_ff9_import.cpp` |
| PS1 Sony SEQ+VAB | `ff5psx`, `ff1psx` | `SonySeqVab` (non-AKAO) | `core/src/codec/psx/sony_seq_import.cpp` |
| PS1 TOSE SNTp | `ff6psx`, `ctpsx` | `ToseSntp` (non-AKAO) | `core/src/codec/psx/sntp_import.cpp` |

All of them land in **one model**: the FF7-shaped `akseq::codec::akao::Sequence` (`core/include/akseq/codec/akao/akao_seq.h:206-225`).
The NES path is the one exception in representation only: its sequence starts carrying the source bytes
(`SourceDriver::Nes`, `akao_seq.h:159-169`) and `nesToAkao` rewrites the events into AKAO opcodes before
anything editable/playable sees them (`core/src/codec/nes/nes_to_akao.cpp:293-300`). Every other importer
writes FF7 opcodes directly. Therefore **rack coverage can be decided from the model's opcode families
alone**, and each driver's contribution is "which of those families its importer emits".

### 1.2 What counts as an effect, and what a rack tab is

The rack has three fixed tabs — Main, Tempo, Markers (`ui/effect_rack_view.cpp`'s `rebuildTabs`) — plus
**one tab per `edit::EffectKind` the selected track touches** (`inUse`), pushed by
`ui/shell.cpp:17867-17879` from `akseq::edit::effectRack` (`core/src/edit/effect_lanes.cpp`, function
`effectRack`). The kinds at `HEAD` were 15: Volume, Pan, VibratoDepth, TremoloDepth, ReverbDepth, PanLfo,
Velocity, SampleOffset, Slur, Legato, PitchWheel, Sustaining, Crossfade, PitchMod, Noise. The in-flight
item removes `PanLfo` and adds `Adsr` (`core/include/akseq/edit/effect_lanes.h:35-121` in the working tree),
leaving 15 effect tabs, up to 18 with the fixed three.

A tab is reported **MISSING** only when all three hold, which is the user's implicit bar:

1. the control exists in a driver's stream **and reaches the model** as per-track events or per-track
   state (not merely in a driver's opcode table);
2. it changes the sound **per track over time**;
3. no rack tab currently exists for it.

Two near-misses are deliberately not called missing tabs, and the doc says why in each case: a family that
is carried but the runtime does not act on (side-chains, delayed toggles), and a family that is per-song or
chip-global rather than per-track (SNES echo FIR/feedback, PS1 reverb preset).

### 1.3 Evidence classes

* **Code claims** cite `file:line` from the audited tree. Importer and player files were not touched by the
  parallel item, so their line numbers are stable; core `edit/` files are being edited concurrently, so
  those claims cite the function/enum instead of a line where it matters.
* **Counts** are quoted from existing censuses rather than re-measured: FF7 `docs/08` §8.3 and `docs/10`
  §10.4; FF4 `docs/24` §13.1; FF5 `docs/44` §7.3b; FF6 `docs/50` §10 and §15.4; FF8 `docs/63` §63.4–§63.5;
  FF9 `docs/71` §3, §4, §6; CT `docs/94` §6F, §6H; the PS1 non-AKAO drivers `docs/110` §3.5, §4.3.
  Section 7 repeats each with its table.
* **Not done here:** no build, no launch of `akseq-qt.exe`, no emulator run. This is a static audit.

---

## 2. The rack after the concurrent ADSR / Pan round

| Tab | Model commands it reads | What the page shows |
|---|---|---|
| Main | every lane the track touches | all lanes at once, plus the tempo band |
| Tempo | `0xE8` (+ the driver range from `edit/tempo_range`) | song tempo map; `0xE9` tempo fades are not drawn |
| Markers | `Sequence::markers` | timeline markers |
| Volume | `0xA3`, `0xA8`, `0xA9` | volume x expression, typed level nodes (docs/91) |
| Pan | `0xAA`, `0xAB`, and (after the round) `0xBC`/`0xBD`/`0xBE` | pan set/ramp plus the pan-LFO band and typed PanLfo nodes (docs/93 §7) |
| Vibrato | `0xB4`, `0xB5`, `0xB6`, `0xDD` | arm/depth/slide/off typed nodes |
| Tremolo | `0xB8`, `0xB9`, `0xBA`, `0xDE` | arm/depth/slide/off typed nodes |
| Reverb / Echo | `0xC2`, `0xC3` (switch); `0xEA`/`0xEB` make the row in use but are not drawn | ON/OFF switch; the depth is hidden by the user's 2026-10-19 decision (docs/92 §2) |
| ADSR (in flight) | `0xAD`–`0xB3`, `0xB7`, `0xBB`, `0xBF` | discrete command rail, one typed node per envelope field |
| Velocity | `NoteVelocities` side table (Materia extension, not AKAO) | per-note velocity lane |
| Sample Offset | `0xF2` / `0xA1` | switch: start at loop point |
| Slur | `0xCC`, `0xCD` | switch |
| Legato | `0xD0`, `0xD1` | switch |
| Pitch Wheel | `0xA4`, plus `0xDA`/`0xDB` as typed nodes (not drawn on the lane) | one-shot slides with a +-12 semitone scale |
| Sustaining | `0xF8`, `0xF9` | switch (alternate voice) |
| Crossfade | `0xF4`–`0xF7` | overlay-voice balance |
| PMOD | `0xC6`, `0xC7` | switch (SPU PMON) |
| Noise | `0xC4`, `0xC5`, `0xAC` (marks in use) | switch |

`0xB4`/`0xB8` are three-operand arm events (delay, rate, shape), which is why the rack can switch vibrato
and tremolo off but `effectOnEvents` returns an empty "add" list for them: the operands are a musical
choice the rack has no business inventing (`core/src/edit/effect_lanes.cpp`, `effectOnEvents`). Effects
with a fixed on-event shape (pan LFO's `0xBC`+`0xBD`, reverb, noise) do get add events.

---

## 3. The per-driver carried-effect matrix

Legend. A tab name = the effect is carried into the model and covered by that tab. `MISS` = carried into
the model, audio-effective, no tab (the finding). `—` = the driver genuinely lacks the command (a fact,
not a gap). `n/e` = present but not a per-track audio effect (note/timing/instrument data). `baked` = the
source mechanism is folded into note spans/keys, so no per-track event exists to display. `song` =
chip-global / song-level state. `unused` = the model can carry it but the retail corpus never uses it.

### 3.1 NES (FF1, FF2, FF3)

| Effect (canonical model opcodes) | FF1 | FF2 | FF3 |
|---|---|---|---|
| Volume / expression (`0xA3`/`0xA8`/`0xA9`) | Vol (`$E0`–`$EF` level programs) | Vol (`$E1`–`$EF`, `$F6` envelope) | Vol (`$E1`–`$EE`, indexed envelope) |
| Pan (`0xAA`/`0xAB`) | — (2A03 is mono) | — | — |
| Pan LFO (`0xBC`–`0xBE`) | — | — | — |
| Vibrato (`0xB4`/`0xB5`/`0xB6`) | — (no vibrato) | Vib (`$F6` pitch-envelope) | Vib (`$F5`–`$F7` pitch-envelope) |
| Tremolo (`0xB8`–`0xBA`) | Vol (volume-envelope zigzag) | Vol (envelope) | Vol (envelope) |
| ADSR (`0xAD`–`0xB3`, modes) | — (no ADSR command; hardware envelope) | — | — |
| Pitch slide / portamento (`0xA4`/`0xDA`/`0xDB`) | — | Pitch (pitch-envelope one-shot ramps) | Pitch (`$F8` hardware sweep) |
| PMOD (`0xC6`/`0xC7`) | — | — | — |
| Noise (`0xAC`/`0xC4`/`0xC5`) | — (noise not in the music engine) | — | Noise (noise channel, `$F9`/`$FA`, kick DAC) |
| Slur (`0xCC`/`0xCD`) | — (import opens with Legato) | — | — |
| Legato (`0xD0`/`0xD1`) | Leg (import opens every track) | Leg | Leg |
| Sustaining / Crossfade (`0xF8`/`0xF9`, `0xF4`–`0xF7`) | — | — | — |
| Sample offset (`0xF2`) | — | — | — |
| Reverb/Echo send (`0xC2`/`0xC3`) | Rev (import-injected, not source) | Rev (import-injected) | Rev (import-injected) |
| Reverb/Echo depth (`0xEA`/`0xEB`) | Rev\* (import-injected constant 10240) | Rev\* | Rev\* |
| Fine tuning (`0xD8`/`0xD9`) | — | — | — |
| Tempo (`0xE8`) | Tempo (`$F9`–`$FE` tables to a constant 150 BPM) | Tempo (`$E0`) | Tempo (`$E0`) |

The NES import deliberately writes volume curves as `0xA8`/`0xA9` expression, so a NES volume macro is
covered by the Volume tab, not a Tremolo tab (`nes_to_akao.cpp:710-826`; the "legato not slur" decision is
at `nes_to_akao.cpp:387-414`). Vibrato is carried from the source's own pitch-envelope shape
(`nes_to_akao.cpp:848-887`). Noise is carried for FF3 only (`nes_to_akao.cpp:889-933`). The reverb and
depth events are an import policy, not something the NES stream contains (`nes_to_akao.cpp:1175-1253`).

### 3.2 SNES (FF4, FF5, FF6, CT)

| Effect | FF4 | FF5 | FF6 | CT |
|---|---|---|---|---|
| Volume / expression | Vol (`$F2` fade→`0xA9`; `$DC` programs→`0xA9`) | Vol (`$D2`/`$D3`; `$F8` master) | Vol (`$C4`/`$C5`; `$F4` master) | Vol |
| Pan | Pan (`$F3`) | Pan (`$D4`/`$D5`) | Pan (`$C6`/`$C7`) | Pan |
| Pan LFO | Pan (`$D9`; delay dropped) | Pan (`$DB`; no delay in source) | — (`$CD` is a pan slide, not an LFO) | Pan (`$CD`/`$CE`, measured triangle LFO) |
| Vibrato | Vib (`$D8`) | Vib (`$D7`) | Vib (`$C9`) | Vib (`$C9`) |
| Tremolo | Trem (`$D7`) | Trem (`$D9`) | Trem (`$CB`) | Trem (`$CB`) |
| ADSR | ADSR (`$DD`→`0xB0`/`0xB1`/`0xB2`/`0xBB`) | ADSR (`$EB`–`$EF`) | ADSR (`$DD`–`$E0`, plus the cartridge slot-envelope bake on `$DC` program changes) | ADSR (`$1F80` per-program envelope bake + commands) |
| Pitch slide / portamento | Pitch (`$D6`→one `0xA4` per covered note) | Pitch (`$D6`) | Pitch (`$C8`) | Pitch (`$C8`) |
| PMOD | PMOD (`$EE`/`$EF`) | PMOD (`$E0`/`$E1`) | PMOD (`$D2`/`$D3`) | PMOD |
| Noise | Noise (`$DF`/`$EC`/`$ED`) | Noise (`$DD`/`$DE`/`$DF`) | Noise (`$CF`/`$D0`/`$D1`) | Noise (`$CF`/`$D0`/`$D1`) |
| Slur | — (no slur command) | baked (index-12 held note suppresses KOFF) | baked (`$E4` real / `$E5` stub) | baked |
| Legato | — | — | — (`$E6`/`$E7` are `ret` stubs) | — |
| Sustaining / Crossfade | — | — | — | — |
| Sample offset | — | — | — | — |
| Reverb/Echo send | Rev (`$EA`/`$EB`→`0xC2`/`0xC3`) | Rev (`$E2`/`$E3`) | Rev (`$D4`/`$D5`) | Rev |
| Reverb/Echo depth | Rev\* (`$D4`→`0xEA`) | Rev\* (`$F5`→`0xEA`) | Rev\* (`$F2`→`0xEA`) | Rev\* |
| Fine tuning | — (per-sample tuning table only) | — (`$E9` dropped; 11 events in corpus) | MISS (`$DB`→`0xD8`; 3 events) | MISS |
| Tempo | Tempo (`$D2`) | Tempo (`$F3`/`$F4`) | Tempo (`$F0`/`$F1`) | Tempo |
| Echo FIR / feedback (chip-global) | song (`$D5` dropped) | song (`$F7` dropped) | song (`$F7`/`$F8` dropped) | song |
| Volume envelope (instrument) | Vol (`$DC` level programs → `0xA9`) | n/e (sample ADSR; per-track overrides → ADSR) | n/e (SRCN ADSR; overrides → ADSR) | n/e |
| Drum / percussion | — | — | n/e (program = sample) | n/e (`$FB`/`$FC` percussion state, kit) |
| Octave / transpose | n/e (`$DA`, `$E1`/`$E2`; baked into keys) | n/e (`$E4`–`$E8`; baked) | n/e (`$D6`–`$DA`; `$D9`/`$DA`→`0xC0` when present) | n/e (same; percussion transpose special case) |
| Time signature / measure | — | — | — | — |

Command-level evidence for each cell is in the importer:
FF4 `akao_snes_v1.cpp:954-1357` (`$D2` tempo, `$D4` depth, `$D5` dropped, `$D6` slide, `$D7` tremolo,
`$D8` vibrato, `$D9` pan LFO, `$DD` GAIN→ADSR, `$EA`/`$EB` send, `$EC`/`$ED` noise, `$EE`/`$EF` pitch
mod); FF5 `akao_snes_v3_convert.cpp:1088-1539` (`$D2`–`$F8`); FF6/CT
`akao_snes_v4_convert.cpp:1260-2231`. The FF6/CT pan difference is measured in docs/94 §6H: CT's `$CD` is
a genuine triangle pan LFO (converted to `0xBC`/`0xBD`/`0xBE`), while FF6's `$CD` is a pan slide (docs/94
line 1103). The FF6/CT ADSR bake is one shared function, `emitSnesSlotEnvelope`
(`akao_snes_v4_convert.cpp:760-783`): FF6 feeds it the cartridge's per-song slot pairs, CT its `$1F80`
per-program table (docs/94 §6F). FF6's corpus ADSR command counts are `$DD` 1,787 / `$DF` 19 / `$E0` 2,779
in 36 songs (docs/50 §10 line 910). FF4's ADSR events are the GAIN-envelope translation
(`akao_snes_v1.cpp:1285-1312`; docs/45 §5, docs/27 §5).

### 3.3 PlayStation AKAO (FF7, FF8, FF9)

| Effect | FF7 | FF8 | FF9 |
|---|---|---|---|
| Volume / expression | Vol | Vol (`0xA3` 1,720 / `0xA8` 29,383 / `0xA9` 1,104) | Vol (`0xA3` 19,145 / `0xA8` 38,830) |
| Pan | Pan | Pan (`0xAA` 1,551 / `0xAB` 92) | Pan (`0xAA` 2,457) |
| Pan LFO | Pan | Pan (`0xBC`/`0xBD` 3 events, 1 song) | Pan (`0xBC`/`0xBD` used; count not published) |
| Vibrato | Vib (`0xB4` 1,077 / `0xB5` 1,075 / `0xB6` 7) | Vib (`0xB4`/`0xB5` 198) | Vib (inherited; not in the never-used list) |
| Tremolo | Trem (`0xB8` 9 / `0xB9` 7 / `0xBA` 1) | Trem (`0xB8`/`0xB9` 5, 1 song) | Trem (inherited) |
| ADSR | ADSR (354 events) | ADSR (182 events / 25 songs) | ADSR (inherited; `0xAD`/`0xB1`/`0xB2` not in the never-used list) |
| Pitch slide / portamento | Pitch (`0xA4` 78; `0xDA`/`0xDB` typed nodes) | Pitch (`0xA4` 12; portamento 0 uses) | Pitch (`0xA4`; portamento unused) |
| PMOD | PMOD (`0xC6`/`0xC7` 2 events) | PMOD (unused) | PMOD (unused) |
| Noise | Noise (unused) | Noise (unused) | Noise (unused) |
| Slur | Slur (`0xCC`/`0xCD` 2,354) | Slur (`0xCC` 136 real; `0xCD` is a driver no-op but imported) | Slur (`0xCC`; `0xCD` real on V3_2, docs/109 §2) |
| Legato | Leg (`0xD0`/`0xD1` 92) | — (`0xD0`/`0xD1` no-ops, dropped by import) | — (same) |
| Sustaining | Sus (`0xF8`/`0xF9` 45) | — | — |
| Crossfade | Xfade (`0xF4`–`0xF7` 118) | — | — |
| Sample offset | SmpOff (`0xF2` 106) | — (`FE 0A` 0 uses, dropped) | — (same) |
| Reverb/Echo send | Rev (`0xC2`/`0xC3` 1,635) | Rev (`0xC2` 1,278 / `0xC3` 6) | Rev (`0xC2` 1,456) |
| Reverb/Echo depth | Rev\* (`0xEA` 97) | Rev\* (`FE 02` 134) | Rev\* (`FE 02` 130) |
| Fine tuning | MISS (`0xD8`/`0xD9` 42) | MISS (`0xD8` 213, 10 songs) | MISS (`0xD8` carried; used) |
| Tempo | Tempo (`0xE8` 224) | Tempo (`FE 00` 240) | Tempo (`FE 00` 258) |
| Volume envelope | n/a | n/e (composed ADSR in the bank) | n/e (composed ADSR in the bank) |
| Drum / percussion | n/e (`0xEC`/`0xED` 53) | n/e (`FE 04` 182 events, 58 songs) | n/e (`FE 04` 285 events, 73 songs) |
| Octave / transpose | n/e (`0xA5`–`0xA7`; `0xC0`/`0xC1` 4) | n/e (baked; `0xC0` event only if the stream has one — 0 in corpus) | n/e (baked; `0xC0` events) |
| Time signature / measure | n/e (`0xFD`/`0xFE` 334) | n/e (`FE 15` 168, `FE 16` 161) | n/e (`FE 15` 230, `FE 16` 280) |

FF7 counts are docs/08 §8.3 (broad census) and docs/10 §10.4 (modulation detail). FF8 counts are docs/63
§63.4.1/§63.4.2 and §63.5.6. FF9 counts are docs/71 §4 and §6, with the vocabulary appendix in docs/77 §2.
FF8's importer passes `0xA3`–`0xCF` through with the driver's no-op slots removed
(`akako_ff8_import.cpp:782-843`); `0xD8`/`0xD9` become model `0xD8` (`:816-830`); `0xD0`–`0xD7`, `0xDC`,
`0xDF`, `0xE0` and everything `>= 0xE1` are dropped (`:804-836`). FF9's mapper is the twin
(`akako_ff9_import.cpp:821-882`). Both importers emit `0xC0` transpose events from the source's transpose
commands in the caller (`akako_ff8_import.cpp:1289-1314`, `akako_ff9_import.cpp:1332-1357`).

### 3.4 PlayStation non-AKAO (Sony SEQ+VAB, TOSE SNTp)

| Effect | FF5PSX / FF1PSX (Sony) | FF6PSX / CTPSX (SNTp) |
|---|---|---|
| Volume / expression | Vol (CC7 squared→`0xA3`, CC11 squared + velocity→`0xA8`) | Vol (record volume x velocity→`0xA3`/`0xA8`) |
| Pan | Pan (CC10/tone pan→`0xAA`, per note) | Pan (`0x84` track pan→`0xAA`; per-note record pan over it) |
| Pan LFO | — (the driver has no LFO; CC/NRPN measured inert) | Pan (`0xD0`/`0xD1` auto-pan→`AA` centre + `BC`/`BD`/`BE`) |
| Vibrato | Vib (streamed bend runs→`B4`/`B5`/`B6`) | Vib (`0xD2`/`0xD3`→`B4`/`B5`/`B6`) |
| Tremolo | — (no tremolo) | Trem (`0xD4`/`0xD5`→`B8`/`B9`/`BA`) |
| ADSR | — (VAB tone data; instrument) | — (patched voice data; instrument) |
| Pitch slide / portamento | Pitch (wheel→instant `0xA4` steps + `0xD8` residual) | Pitch (`0xD6`–`0xDA` quadratic slide→`0xA4` ramps + onset key offset) |
| PMOD | — (bend only) | — (no pitch modulation) |
| Noise | — | Noise (`0x8C` explicit-voice trigger→`0xC4` noise track + `0xAC`) |
| Slur | — (no slur/sustain; measured) | — (no slur/tie/rest; overlap is a new voice) |
| Legato | — | — |
| Sustaining / Crossfade / Sample offset | — | — |
| Reverb/Echo send | Rev (per-tone reverb flag→`0xC2`/`0xC3`, per note) | Rev (`0x8A`/`0x8B` send→`0xC2`/`0xC3`, per note) |
| Reverb/Echo depth | — (routing only; type/preset in the header) | Rev\* (`0xA2` reverb volume→`0xEA`) |
| Fine tuning | MISS (`0xD8` 910 + 103) | — (0x88/0xC0 tuning baked into keys) |
| Tempo | Tempo (SEQ tempo) | Tempo (global lane) |
| Volume envelope | n/e (VAB tone ADSR) | n/e (patch ADSR) |
| Drum / percussion | — (GM programs; instrument) | n/e (`0x8C` trigger / kit rows) |
| Octave / transpose | n/e (baked) | n/e (`0xC0` baked into keys) |
| Time signature / measure | — | — |

Sony evidence: `sony_seq_import.cpp:14-40` (header contract), `:1872-1958` (bend classification into
`B4`/`B5`/`B6`, `A4`, `D8`), `:2016-2072` (per-note `A3`/`A8`/`AA`/`C2`/`C3`), `:2090-2145` (mid-note
controllers); measurements and carried totals in docs/110 §3.5 (FF5PSX 910 `D8`, FF1PSX 103 `D8`).
SNTp evidence: `sntp_import.cpp:1398-1421` (`AC`, `EA`), `:1441-1450` and `:1481-1689` (four frame-clock
modulators into `B4`/`B5`/`B6`, `B8`/`B9`/`BA`, `BC`/`BD`/`BE`), `:1942-2010` (`AA`, `A8`, `C2`/`C3`,
`A4`), `:1977-2170` (pitch-slide ramps and mid-note pitch automation), `:2345-2353` (noise track);
measurements in docs/110 §4.2-§4.3, source opcode map in docs/102 §7.1.

### 3.5 What the matrix says

* **Every effect that has a tab is carried by at least one retail driver**, and every tab's motivating
  driver exists: Volume/Pan/Vibrato/Tremolo/Noise in all families where the command exists; ADSR in all
  five AKAO console families; Reverb/Echo send in every family; Slur/Legato only on the PS1 side (the SNES
  gate/slur mechanisms are baked into note spans, which is why no SNES import produces `0xCC`/`0xD0`);
  Sustaining/Crossfade/Sample offset only on FF7 (its own opcodes).
* **The carried-but-invisible fine-tuning family is no longer invisible.** This audit's rank-2 MISS
  (`0xD8`/`0xD9`) was closed by `f28e180`, which added the four standing-pitch typed nodes
  (`TransposeSet`/`TransposeAdd`/`TuningSet`/`TuningAdd`); the NDS round's item **B0** (below, §3.6) makes
  them *reachable* for a track whose only pitch content is that standing state — the shape an NDS import
  produces for `0xC3`/`0xC4`.
* **ADSR was the other missing tab**, at the audit's `HEAD`; it landed in the concurrent item.

### 3.6 Nintendo DS / Nitro (2SF + SDAT/SSEQ), added 2026-10-21 (docs/121)

The fifth source family, and the third non-AKAO one. It lands in the same model with the same effect
vocabulary, so it needs **no new tab and no new typed-node kind**: every DS effect maps onto a family the
rack already has, and the two that do not (`priority`, `sweep pitch`) are reported rather than modelled.
The census and the exact conversion formulas are docs/121 §4/§6 and the round's
`scratch/nds/research/effects/model_opcodes.md`.

| Effect | DS command | Carried as (model opcode) | Rack tab / node |
|---|---|---|---|
| Volume | `0xC1` | `0xA3` = 127·(v/127)² | Volume (VolumeSet) |
| Player volume | `0xC2` | folded into every `0xA3` (the DS multiplies them) | Volume |
| Expression | `0xD5` | `0xA8` = 127·(e/127)²·(velocity/127) | Volume (ExpressionSet) |
| Velocity (no AKAO field) | note operand | baked into `0xA8` at the note | Volume (docs/114 §5 precedent) |
| Pan | `0xC0` | `0xAA` identity | Pan (PanSet) |
| Transpose | `0xC3` | `0xC0` identity | Pitch (TransposeSet) |
| Pitch bend + range | `0xC4`/`0xC5` | `0xC0` whole semitones + `0xD8` residual | Pitch (TransposeSet + TuningSet) |
| Modulation depth/speed/type/delay | `0xCA`–`0xCD`, `0xE0` | `0xB4`+`0xB5` (pitch), `0xB8`+`0xB9` (volume), `0xBC`+`0xBD` (pan) by type | Vibrato / Tremolo / Pan |
| ADSR rate/level | `0xD0`–`0xD3` | `0xAD`/`0xAE`/`0xAF`/`0xB2`, chosen **by measured time** (the DS envelope is the driver's own 5.2095 ms step law; the DS sustain level is a square level; decay+sustain are a pair; slow decays become a hold). No new node kind: the ADSR tab's four field nodes already carry them | ADSR |
| Portamento | `0xCE`/`0xCF` | `0xDA`/`0xDB` (corpus never uses them) | Pitch (PortamentoArm/Off) |
| Tie | `0xC8` | `0xCC`/`0xCD` (corpus never uses it) | Slur switch |
| Tempo | `0xE1` u16 BPM | `0xE8` = round(BPM·214.998204) | Tempo |
| Loop | `0xD4`/`0xFC`, backward `0x94` | `0xC8` + `0xC9`(passes)/`0xCA`; `Track::loopPoint/loopEnd` | Main/timeline |
| Priority | `0xC6` | reported (2,130 sites) | — |
| Notewait | `0xC7` | decode rule, reported | — |
| Portamento control key | `0xC9` | reported (0 sites) | — |
| Mod range | `0xCD` | reported (52 sites; the model's depth has no range axis) | — |
| Pan-LFO delay | `0xE0`, type 2 | reported (the model's `0xBC` has no delay operand) | — |
| Sweep pitch | `0xE3` | reported (law unestablished) | — |
| Random / variables / if | `0xA0`–`0xA2`, `0xB0`–`0xBD`, `0xD6` | reported (0 in the corpus) | — |
| Unknown bytes | `0x82`–`0x92`, … | reported and the track stops there | — |
| Reverb / echo | — | **none: the DS has no reverb unit.** Import is dry (`reverbType 0`, no `0xC2`/`0xEA`); the Reverb/Echo tab's ON/OFF switch stays available and Song Info's DSP Reverb card is the preset avenue | Reverb/Echo |

**The one thing this round had to fix in the rack is reachability, not coverage (B0).** The four
standing-pitch node kinds added by `f28e180` could not be reached or drawn for a track whose pitch content
is ONLY the standing state — which is exactly what an NDS import emits for `0xC3`/`0xC4`. B0 adds the four
opcodes to `effectRack`'s `pitchWheelSeen`, synthesises the Pitch lane from state commands when there is no
gesture, and converts a tuning node's raw byte through the model's own law before the ±12-semitone glyph
mapping (`TuningSet`'s operand is 0.09375 semitones per unit, not a semitone value). No new registrations.

---

## 4. The missing-tab list, ranked

Ranked by (does the runtime act on it) x (how much retail material uses it) x (who carries it). Counts are
quoted per family; a count marked "not published" means the corpus uses the opcode but no document gives a
number.

| Rank | Candidate tab | Carried by | Evidence / corpus counts | Verdict |
|---|---|---|---|---|
| 1 | **ADSR** (`0xAD`–`0xB3`, `0xB7`/`0xBB`/`0xBF`) | FF4, FF5, FF6, CT, FF7, FF8, FF9 | FF7 354 events (docs/08 §8.3); FF8 182 events in 25 songs (docs/63 §63.5.6); FF6 4,585 events, `$DD` 1,787 / `$DF` 19 / `$E0` 2,779 in 36/3/36 songs (docs/50 §10 line 910); FF5 341 ADSR-family events in 52/67 songs (docs/44 §7.3b, `$EB` 91 / `$EC` 22 / `$ED` 47 / `$EE` 137 / `$EF` 44); FF4 `$DD` release translation (docs/45 §5); CT per-program `$1F80` bake (docs/94 §6F); FF9 inherits (docs/71 §6). Player acts on it (`player.cpp:850-876`). | **Needed now — landing in the concurrent item.** This audit confirms it was the only mandatory gap. |
| 2 | **Fine tuning / detune** (`0xD8`/`0xD9`) | FF7, FF8, FF9, FF6/CT, Sony PSX, NDS | FF7 42 (docs/08 §8.3); FF8 213 in 10 songs (docs/63 §63.4.2); FF6 3 after 1/16-semitone quantisation, from 15 `$DB` commands in 8 songs (docs/50 §15.4); FF9 carried and used (importer at `akako_ff9_import.cpp:855-869`; not in docs/71 §6's never-used list); Sony FF5PSX 910 + FF1PSX 103 (docs/110 §3.5); NDS 17,533 pitch-bend events whose residual is exactly this register (docs/121 §6.3). Player applies it (`player.cpp:949-956`). | **Came true as an annotation, and is now reachable.** `f28e180` added the standing-pitch typed nodes (`TransposeSet`/`TuningSet`), and the NDS round's **B0** makes the Pitch tab appear for a track whose only pitch content is that standing state — the case the NDS import creates. No new tab; see §3.6. |
| 3 | **Reverb/Echo depth** (`0xEA`/`0xEB`) | FF4/FF5/FF6/CT (EVOL→`0xEA`), FF7, FF8, FF9, SNTp, NES (import constant) | FF7 97 (docs/08 §8.3); FF8 `FE 02` 134 (docs/63 §63.4.4); FF9 `FE 02` 130 (docs/71 §4); SNES EVOL mapped by each converter; SNTp `0xA2` (`sntp_import.cpp:1406-1422`). | **Not needed as a tab.** The tab exists as an ON/OFF switch by the user's explicit 2026-10-19 ruling; docs/92 §4 says a depth display "belongs in the effect's settings, not in a lane the user has asked to be a switch". Optionally a settings readout later. |
| 4 | **Portamento** (`0xDA`/`0xDB`) | FF7, FF8 (pass-through) | 0 uses in the FF7 and FF8 corpora (absent from docs/08 §8.3; docs/63 §63.4.2 lists 0/0), never used in FF9 (docs/71 §6), no such command on any SNES/NES family. | **Not missing.** The Pitch tab already appears for it, and portamento is already a typed node pair (`core/src/edit/effect_nodes.cpp:713-729`); only the lane curve omits it, and there is no corpus material to draw. |
| 5 | **Noise clock** (`0xAC`) | FF3, FF4, FF5, FF6/CT, FF7, FF8, FF9, SNTp | The Noise tab already exists whenever `0xAC`/`0xC4` is present; the clock value itself is not drawn. FF7/FF8 corpora never set it (docs/08 §8.3; docs/63 §63.4.1 `0xAC` 0). | **Covered by an existing tab.** A clock-value node in the Noise tab would be a small nice-to-have, not a new tab. |
| 6 | **Vibrato/Tremolo/Pan rate fades** (`0xE4`/`0xE5`/`0xE6`) | FF9 only | 9 `0xE6` events in one song (127 Frontier Village Dali), `0xE4`/`0xE5` never used (docs/71 §3). | **Out of scope for the rack now:** not imported (FF9 mapper drops `>= 0xE1`, `akako_ff9_import.cpp:875-881`) and not implemented by the Player. If they are ever carried, they are Step nodes on the existing Vibrato/Tremolo/Pan tabs, not new tabs. |
| 7 | **Pitch/volume side chains** (`0xD4`–`0xD7`) | FF7 vocabulary; FF8/FF9 drop them | 0 uses in all three PS1 corpora (docs/08 §8.3; docs/63 §63.4.2 0/0; docs/71 §6 never-used); the Player has no handler (falls through `player.cpp:1097-1098`); FF8/FF9 importers drop them. | **Out of scope.** Not audio-effective in this Player and never used. |
| 8 | **Delayed toggles** (`0xCE`/`0xCF` noise, `0xD2`/`0xD3` pitch mod) | FF7 vocabulary; FF8/FF9 pass `CE`/`CF`, drop `D2`/`D3` | 0 uses everywhere; Player ignores them. | **Out of scope.** Same reason as rank 7. |

### 4.1 Why ADSR is "needed now" and nothing else is

ADSR is the only family where all three conditions hold at `HEAD`: the events are in the model
(`effectRack` would have had no row for them), the Player applies them field by field, and every AKAO
console driver except the three NES engines emits them (FF4, FF5, FF6, CT, FF7, FF8, FF9; the two
non-AKAO PSX imports carry the envelope as instrument data instead). Every other rank-2/3/4/5 candidate
fails at least one condition — tuning has no row but is a pitch annotation (condition 3 is arguable and
its units argue for an annotation); reverb depth is deliberately a switch; portamento and noise clock
already have a tab or typed nodes; rate fades are not in the model or the Player; side-chains and delayed
toggles are inert and unused.

---

## 5. Out-of-scope register (one line each)

These are per-track or song-level controls that a "did we miss a tab?" sweep will surface. None of them
meets all three conditions, and each is listed with the reason so a later round does not have to re-derive
it.

| Family | Where it exists | Why no rack tab |
|---|---|---|
| Echo FIR / feedback / echo-volume (`$D5` FF4, `$F7` FF5, `$F7`/`$F8` FF6; `Sequence::snesEcho`) | SNES only | **song-level, chip-global** (docs/77 §3 item 2). The model carries it on `Sequence::snesEcho` (`akao_seq.h:177-204`) for playback/export; it is not a per-track lane. The importers drop the per-track command with a tally (`akao_snes_v1.cpp:1017-1029`, `akao_snes_v3_convert.cpp:1532`, `akao_snes_v4_convert.cpp:2061-2066`). |
| Volume-envelope programs (NES `$E0`–`$EF`/`$F6`; FF4 `$DC`) | FF1/FF2/FF3, FF4 | **covered**: they land as expression events and are drawn by the Volume tab (`nes_to_akao.cpp:710-826`; `akao_snes_v1.cpp` `$DC` case → `0xA9`). |
| Instrument envelope (FF5/FF6/CT SRCN ADSR, FF8/FF9 region ADSR, VAB tone ADSR, SNTp patched envelope) | FF5/FF6/CT, FF8/FF9, Sony, SNTp | **instrument data**, not sequence events. Per-track overrides on SNES/PS1 land in the ADSR tab; FF7's bank holds the base. |
| Drum / percussion mode (`0xEC`/`0xED` FF7; `FE 04`/`FE 05` FF8/FF9; `$FB`/`$FC` CT) | FF7/FF8/FF9/CT | **instrument selection**, not an effect on a sounding voice; the Player models it as `CueKind::Drum` (`player.cpp:788-803`). FF8/FF9 counts: 182/285 drum-on events (docs/63 §63.4.4, docs/71 §4). |
| Octave (`0xA5`–`0xA7`) and transpose (`0xC0`/`0xC1`) | all AKAO families | **note pitch data**, folded into note keys or emitted as a stream command; the design already ruled it an annotation, not a lane (docs/93 §7). FF7's combined `0xC0`/`0xC1` count is 4 (docs/08 §8.3). |
| Time signature / measure (`0xFD`/`0xFE`, `FE 15`/`FE 16`) and tempo fades (`0xE9`, `FE 01`) | FF7/FF8/FF9 | **timing**, not audio; the Tempo tab shows the tempo map and Markers shows markers. All tempo-fade forms have 0 uses in the three PS1 corpora. |
| FF4 `$DE` DurationRate | FF4 | **note length scaling**, dropped by the converter with a tally (`akao_snes_v1.cpp:1265-1268`). |
| FF5 `$F9` loop break, FF6/CT CPU counters (`$F9`/`$FA`), FF7/FF8/FF9 jump/branch families | all | **control flow**, consumed by the decoder/loop expander, not an effect. |
| `0xCB` ResetVoiceEffects, `0xDC` FixedDuration, `0xDF` PanLfoFade | FF7 vocabulary; FF8/FF9 `DF` dropped | 0 uses in the PS1 corpora; the Player has no case for `CB`/`DC`/`DF` (`player.cpp:1097-1098` default). |
| `0xE0` FF8 real command; FF9 `0xE1`/`0xE2` events; `FE 0E`/`FE 0F` patterns | FF8/FF9 | Unknown or zero-use: `0xE0` 0 uses (docs/63 §63.4.4), `E1`/`E2` 0 uses (docs/71 §3), patterns 0 uses (docs/71 §4). |
| FF8/FF9 reserved-voice and allocator commands (`FE 10`/`FE 11`/`FE 1D`/`FE 1E`) | FF8/FF9 | **voice allocation**, handled by the Player's allocator as `CueKind::ReservedVoices` only for a `LowestPriority` session (`player.cpp:1077-1096`), not a per-track effect lane. |
| FF8 `FE 1C` key-adjust window (3 events, 2 songs) | FF8 | Semantics not established (docs/63 §63.4.4); not imported; not audio-effective in this Player. |
| FF5/FF6 master volume (`$F8`, `$F4`) | FF5/FF6 | **song-level**; both converters fold it into per-track `0xA3` volume, which the Volume tab already draws (docs/77 §1). |
| FF4 per-sample tuning table (ARAM `$FF00`) | FF4 | **instrument data**, uninterpreted (docs/77 §1). |
| Per-note velocity | none — Materia extension | Already a tab (`EffectKind::Velocity`); not an AKAO feature at all (`effect_lanes.h`'s own note). |

---

## 6. Recommended next tabs

1. **Ship the ADSR tab (in flight).** Nothing in this audit changes its scope, and no other tab is
   needed now.
2. **Next increment, optional: a Tuning annotation in the Pitch tab.** Show the `0xD8`/`0xD9` state as a
   read-only annotation band or typed node beside the slide/portamento nodes: the model and Player already
   carry it, the counts are real (FF8 213, Sony 1,013, FF7 42, FF6 3), and docs/93 §7 already reserved a
   place for it. This is the only carried-but-invisible control family left.
3. **Optional micro-increments, not tabs:** a readout of `0xAC`'s clock value in the Noise tab (the tab
   already appears for it), and a reverb-depth readout in the effect's settings if the user ever wants one
   (docs/92 §4 forbids putting it back on the switch lane).
4. **Nothing else.** The register in section 5 is the rest of the answer: side-chains and delayed toggles
   are inert in this Player and unused in the corpora; echo FIR/feedback, master volume and reverb preset
   are song-level; drum mode, envelopes, octave/transpose and tuning-units are instrument/note data; rate
   fades are FF9-only, 9 events, and not yet imported or played.

**Regression guard worth adding (not done here, because this audit changed no code):** a test that walks
the model's opcode table and asserts every audio-effect opcode family is either covered by an
`EffectKind`/typed node or named in the section-5 out-of-scope list. That would make "a new model effect
appeared with no tab and no decision" a test failure instead of a future audit.

---

## 7. Sources

| Claim | Source |
|---|---|
| Rack tabs, per-effect pages, fixed Main/Tempo/Markers | `ui/effect_rack_view.cpp` (`rebuildTabs`, `RackTabBar`); `ui/shell.cpp:17867-17879` (`refreshEffectRack`) |
| Effect kinds and what each lane reads | `core/include/akseq/edit/effect_lanes.h` (`EffectKind`); `core/src/edit/effect_lanes.cpp` (`effectLanes`, `effectRack`) — being edited for ADSR/Pan in the same round |
| Typed nodes incl. portamento | `core/include/akseq/edit/effect_nodes.h`; `core/src/edit/effect_nodes.cpp:713-729` |
| Player's effect handling | `core/src/play/player.cpp:717-1099` (cue build), `:853-876` (ADSR), `:888-1016` (LFOs), `:949-956` (tuning), `:1028-1076` (pitch/reverb) |
| NES import mapping | `core/src/codec/nes/nes_to_akao.cpp:30-75` (opcode constants), `:387-414` (legato/slur opening), `:678-826` (slides/volume), `:848-933` (vibrato/noise), `:1175-1253` (reverb injection) |
| FF4 mapping | `core/src/codec/snes/akao_snes_v1.cpp:954-1357`; docs/24 §13.1 (modulator census); docs/27 §5, docs/45 §5 (GAIN→ADSR) |
| FF5 mapping and census | `core/src/codec/snes/akao_snes_v3_convert.cpp:1088-1539`; docs/44 §7.3b (opcode counts and the 52/67 ADSR-family songs) |
| FF6/CT mapping and census | `core/src/codec/snes/akao_snes_v4_convert.cpp:1260-2231`; docs/50 §10 line 910 (ADSR command counts), §15.4 (`$DB` tuning); docs/94 §6F (ADSR bake), §6H (CT pan LFO) |
| FF7 corpus counts | docs/08 §8.3 (broad census: ADSR 354, `0xD8`/`0xD9` 42, `0xEA` 97, etc.); docs/10 §10.4 (modulation counts) |
| FF8 corpus counts | docs/63 §63.4.1, §63.4.2, §63.4.4, §63.5.6; `core/src/codec/akao/akao_ff8_import.cpp:782-900`, `:1289-1425` |
| FF9 corpus counts | docs/71 §3 (length table + `E6` 9 events), §4 (`FE` counts), §6 (never-used opcode list); `core/src/codec/akao/akao_ff9_import.cpp:821-937`, `:1332-1375` |
| Sony SEQ+VAB mapping/counts | `core/src/codec/psx/sony_seq_import.cpp:14-40`, `:1872-1958`, `:2016-2145`; docs/110 §3 |
| TOSE SNTp mapping/counts | `core/src/codec/psx/sntp_import.cpp:1398-1421`, `:1441-1689`, `:1942-2170`; docs/110 §4; docs/102 §7.1 |
| Effect-lane design decisions (Pitch annotations, ADSR needed, reverb switch) | docs/91, docs/92 §2/§4, docs/93 §3/§7 |

**Maintenance rule.** If a driver gains a command that reaches the model, add a matrix cell and either a
tab name or a section-5 row with its reason. If a corpus census changes, update the count in section 3/4
rather than the prose. A candidate that cannot cite a driver, a model opcode or a corpus count is not
evidence of a missing tab.
