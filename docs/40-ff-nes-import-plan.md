# Importing Final Fantasy 1/2/3 (NES) into this application — the plan, grounded in the BPS Game Boy engine

**Documentation only — a plan, not an implementation.** No product code was or should be touched by
this document. It studies the user's existing Game Boy → sample-playback system
(`C:\bps_engine\snes_engine` + the `C:\bps_engine` tracker around it — "BPS", Beyond Paragon Synth),
extracts the **sample tactics** that already work there, and lays out how *this* application should
import FF1/FF2/FF3 music using them. The format knowledge it builds on is docs/35 (the 2A03
baseline), docs/36–38 (the three engine formats), and docs/39 (the conversion guide).

Evidence tags as in docs/35; BPS facts are tagged **[B]** (read from the BPS tree, with the file
named) and inherit [D]/[inference] when they are code readings vs. my reasoning.

---

## 1. What the BPS Game Boy system actually does — the tactics worth adopting

The BPS pipeline is: a `.mgb` GB-tracker song (encrypted; `mgb_parser` decrypts and parses pattern
grids of `[note][inst][ef1t][ef2t][ef3t][v][v][v]` cells per channel) → a converter
(`gb_exporter/export_project.py` + the `mgbplay` Python engine) → **per-song SPC700 data**
(`converted/<song>_instruments.inc` = instrument-macro bytecode + pointer table,
`converted/<song>_sequencer.inc` = the sequence stream) → the SNES SPC700 driver
(`snes_engine/spc_driver/spc_bootstrap.asm`) which plays it on the S-DSP **with samples** [B].
That is the same shape as this repository's FF7 model (per-song data + a driver + sample bank), so
its tactics transplant well. The ones that matter:

### T1 — Fixed waveforms become synthesized single-cycle samples
The GB's four duty waves are not recorded from hardware; `tools/gen_single_cycle_brr.py` **generates
single-cycle BRR waveforms** (one period per sample), and `spc_driver/samples.asm` /
`samples_single_cycle.asm` hold the resulting sample directory [B]. The NES analogue is exact and
even simpler: the four pulse duties are fixed waveforms (docs/35 §1.1), so the FF import's pulse
samples should be **generated single-cycle BRR at the NES period law**, not sampled from an
emulator. The triangle channel likewise (one 32-step wave).

### T2 — Per-voice-class pitch tables and an explicit frequency→pitch law
The driver keeps separate `Note_Pitch_Table` (pulse) and `Wave_Pitch_Table` (wave, full GB pitch
range) with **pitch tiers** (`PULSE_SHIFT`: 32/64/128-sample references) so each sample class plays
in tune across its range, and converts GB frequency to SNES pitch with one explicit law,
`pitch = 540288/(2048−freq)` [B, `spc_driver_architecture.md` §2]. The NES analogue: one pitch law
per voice class — pulse `f = f_CPU/(16·(t+1))`, triangle the same t one octave down, noise
period-table entries — compiled into **unity-key/fine-tune fields per articulation** (the exact
fields docs/12 already carries: `unityKey`, `fineTuneCents`), so the existing player tunes samples
the way BPS's tables do.

### T3 — Mutable waveform memory compiles to samples at runtime; immutable ones are generated
The GB wave channel's RAM can change per note, so BPS **compiles it to BRR in place while the voice
stays keyed** (`CompileWaveRuntime`, fixed SRCN 19 pointing at a `Dynamic_Wave_Buffer`) — real-time
sample streaming [B]. The NES has no mutable waveform memory (docs/35 §1), so FF1–FF3 need none of
that machinery — the tactic survives as its exception: **the FF3 kick is a runtime-synthesized
sound** (a `$4011` full-scale pulse, docs/38 §3), and BPS's own lesson applies — generate it once
in the application through the documented mixer + filter model rather than trying to model it as
an instrument (docs/39 §5 is the recipe).

### T4 — Noise is a mapping table, not a channel type
BPS maps the GB LFSR noise channel through `noise_map.json`: a **16×16 cell table keyed by the
noise register state, each cell → `{index, mode}` — a sample index plus long/short LFSR mode** —
rendered by `noise_synth.cpp` [B]. The FF3 analogue is direct: the noise key table is 48 entries
(docs/38 §2.6) across four octave classes (white, periodic, hi-hat preset, snare preset) → build an
**FF3 noise map** of the same shape (noise value → sample index + periodic/white mode + the ~50-cent
sharpness correction for the 93-step loop), and FF1/FF2 need no noise music mapping at all (their
noise is SFX-only, docs/36 §1, docs/37 §1).

### T5 — Instruments are portable macro bytecode interpreted per voice
BPS compiles each GB instrument into a small **SPC700 macro bytecode** — the zelda dump shows
opcodes for waveform/duty (`$01 $80`), a WAVE command with the 16 wave-RAM bytes (`$0A …`), wave
volume (`$05`), explicit frequency (`$04 lo hi`), and termination (`$02`) — indexed by a per-song
`Inst_Table` at ARAM `$2000`, with per-channel macro state (pointer, wait counter, 0–15 volume,
period, direction, flags) in the direct page [B, architecture §2 + `converted/zelda_instruments.inc`].
This repository should **not** port that interpreter: its own model is already the better home for
NES instruments. An NES "instrument" (docs/39 §3.2) becomes **AKAO data** — a program per
(duty/volume-envelope/pitch-envelope) triple plus sequence-level events where the target cannot
express the field — which is the same decomposition BPS performs, just resolved against AKAO
instead of a custom macro VM.

### T6 — Envelopes are software-stepped at the tick, with GAIN mode, not ADSR
BPS replicates the 16-level DMG decay curves by configuring voices in **GAIN mode (ADSR disabled)
and stepping the volume itself every 60 Hz tick** [B, architecture §5] — because ADSR cannot
reproduce those curves. Its Enhanced mode adds an 8.8 fixed-point **smooth ramp grid-locked to the
envelope's own duration** (`2048/period` per frame) as an optional quality layer [B, §7]. The NES
envelopes (FF1's 32-entry patterns, FF2's frame tables, FF3's ASR + fade-rate — docs/36 §4,
docs/37 §3, docs/38 §4) are the same kind of curves, and this repository's player is *already* a
cue-stepping renderer, so the tactic translates as: **NES volume envelopes import as sequence-level
volume events stepped at the player's tick** (the docs/39 §3.2 rule), never compressed into ADSR;
the smooth-ramp idea is then the player's existing interpolation, not new machinery.

### T7 — Declicking is a discipline, and BPS paid for learning it
Deferred atomic key-on flush, mute → key-off → 1 tick → re-key, note-on velocity = the envelope's
current level (because **the S-DSP resets ENVX only on the frame after KON**, so a naive note-on
plays the previous note's envelope = the "intermittent blip" they fixed), and the note-on-frame
mute [B, architecture §5 + the 2026-08-16 notes]. This repository's player will hit the *same*
ENVX-after-key-on behavior the moment FF NES notes start re-keying voices — adopt the rule up
front: **a re-keyed voice must start silent and reach its level on the first envelope step after
KON**.

### T8 — Tuning is gated, and "obvious fixes" are forbidden without calibration
BPS carries a hard-won rule in `export_project.py`: the wave and pulse tables share root keys and
**no octave shift** — an earlier attempt to "fix" the wave table to match the engine's internal
half-frequency rule produced "+856 cents" calibration errors and was reverted; `tuning_gate.py`
pins the preset tuning [B]. Two translatable rules: (a) every synthesized NES sample gets a
**measured tuning gate** (render one octave, compare against the period law in cents); (b) the
triangle's one-octave-down hardware behavior is a property of the *sample's unity key*, decided
once by measurement, never "fixed" twice.

### T9 — Per-song banks, exactly like AKAO
BPS emits instruments per song and streams the sequence into ARAM at runtime; sample directories are
page-aligned [B]. This is already this repository's FF4 finding ("the driver uploads only what the
song needs", docs/24 §4) — the FF NES import should do the same: **one synthesized bank per song
set, containing only the duties/triangle/noise samples that song's instruments select**.

### T10 — Audition and export paths outside the engine
BPS keeps `samples_wav/` previews and a `project_export.sf2` so the sample bank can be auditioned
and reused outside the ROM [B]. The FF NES bank should do the same: emit WAV/SF2 previews of the
synthesized bank (the FF7 preview-bank precedent in this repo), which doubles as the tuning gate's
fixture.

**What deliberately does NOT carry over:** the SPC700 driver itself and its macro VM (T5) — this
application plays through its own DSP/cue model and AKAO codecs; BPS's PMON carrier/modulator voice
pairs for vibrato (architecture §4) — unnecessary where the renderer applies modulators in software
with measured laws (docs/32); and BPS's GB-declick hardware-click emulation modes — NES-specific
artifacts are documented (docs/35) but none needs a compatibility mode.

---

## 2. The import plan for FF1/FF2/FF3, phase by phase

Each phase ends with something reviewable; none of this is implemented. Phase numbering continues
the convention that a phase's exit criteria are testable.

### Phase 0 — Decisions (RESOLVED by the user, 2026-10-10)

1. **Bank style: hybrid** — synthesized tonal voices plus, for anything the synthesizer cannot
   faithfully make, the in-app procedural synthesis of §5/docs/39 §5. With decision 4 below
   (no recordings from the originals), *every* bank member is generated by the application: the
   "hybrid" split that remains is **native target generators where they fit vs. synthesized
   samples where they do not** (the noise strategy, Phase 2).
2. **Input: iNES ROMs.** NSFs are rip containers — the game's driver is not what runs and the
   song/sfx split, the kick channel's identity and the envelope banks live in the driver, which is
   exactly what docs/36–38 document against ROM addresses.
3. **Output target: the master format first.** Not "the FF7 player" as a special case — see §3:
   every source driver imports **into** one master sequence model, and every playback/export
   driver converts **out of** it, so driver-to-driver work is never N×M troubleshooting.
4. **No recorded assets.** The FF3 kick is **synthesized in the application** through the APU
   mixer + output-filter model (docs/39 §5 is the recipe); "as close as possible" is achieved by
   getting the model right, and the gate pins the model (Phase 4), not a reference recording.

Song scope remains a scheduling choice, not a blocker: start with one feature-complete song per
game (FF3 "Battle" or "This is the Last Battle" — noise presets, kick, loops, vibrato, slides;
FF2 "Main Theme" — envelopes + the sq2-stub idiom; FF1 "Battle"/"Overworld" — tempo tables,
envelope patterns, infinite loops), then batch the rest.

### Phase 1 — Format registry and decoders (per game)
* A `driver.h`-style constexpr registry per game: tick law, length table, channel count, envelope
  table addresses, pointer-table addresses — constants stored beside their sources, asserted, in
  the `config/driver.h` style (docs/32 §5's pattern).
* Decoders walking docs/36 §2 / docs/37 §2 / docs/38 §2 command tables into the internal event
  model. The known traps are already documented and each needs its decoder rule:
  FF1's triangle-only rests + per-channel tempo tables + n+1 loop counts (docs/36 §2, §6);
  FF2's sq2-stub jumps into sq1 data, the sq1-pitch/tri-volume RAM alias (treat sq1 vibrato as
  unreliable, docs/37 §3.2), and global end-of-track; FF3's tie-must-follow-note, shared channel
  data across track ids (docs/38 §1.1), and the kick channel as an event stream (docs/38 §3).
* **Loops as edges** per docs/39 §6.2 (`loops[]`, `loopExits[]`, song loop), because all three
  engines allow exits whose destination is not their begin.
* Exit criteria: every song in all three games decodes with zero unknown bytes; the decoded event
  count and digest per song pinned (the docs/04 oracle rule, D10).

**Implemented (2026-10-10).** The registry is `core/include/akseq/codec/nes/nes_drivers.h`, a
`config/driver.h`-style constexpr table of the three games' ROM layouts — channel counts, engine
bank and CPU window, the bank's ROM file offset, the tick law (FF1's frame tick vs FF2/FF3's BPM
byte), the length/pitch/envelope/noise table addresses, and the track tables with their first
header row — every field citing the document that owns it (`docs/36`, `docs/37`, `docs/38`). It is
asserted twice over: `static_assert`s keep the addresses inside their windows and require each
game's documented "song data starts here" to equal its pointer table plus its own entries (FF1
`$80C0` = the Prelude, FF2 `$9E4B`, FF3 `$A032`), while `tests/nes_drivers.cpp` (129 checks) checks
the table against the decoders' own accessors and against the documents' *quoted file offsets* —
so the table, the code and the prose cannot drift apart. `kNesFf3TrackTables` also carries the
five FF3 music banks and the `36:8C77` correction.

The digests are pinned too, through `scratch/nes/digest_pins.py` + the three validators: each walk
accumulates an FNV-1a digest over every byte it visits with its address and tick, folds the
channels into one digest per song, and compares it against `scratch/nes/pinned_ff{1,2,3}_digests.json`
(24/31/65 songs and 9,903/12,665/29,831 notes). A first run writes the baseline; every later run
must match, and a lost or added song is a failure rather than an omission. Verified to *bite*: with
one digest and one note count corrupted by hand the run exits 1 and names both songs and both
fields, and the clean re-run passes again.

### Phase 2 — Sample bank synthesis (the BPS tactics, T1/T2/T4/T8/T9/T10)
* **Pulse duties**: four single-cycle BRR waveforms generated at the NES duty shapes, tiled like
  BPS's tables (a tiled single cycle shortens the interpolation stretch — T1), one articulation per
  (duty × pitch tier), unity key derived from the pulse period law, fine-tune cents measured (T8's
  gate).
* **Triangle**: one 32-step single-cycle sample; its unity key encodes the one-octave-down law once
  (T2/T8).
* **Noise (FF3)** — per the user's design (2026-10-10): **every noise instrument imports as a
  placeholder program** (an SFX sample or a sine — the sample is never meant to sound) **plus a
  noise flag in the sequence**. The bank builder therefore supplies only the placeholder; the
  tonal periodic rows (octaves 2–3) are a recorded fidelity option — synthesized looped samples —
  taken only if the flag+`DF` approximation is judged too far (docs/39 §3.3). FF1/FF2: no noise
  bank.
* **Kick (FF3)**: **procedural synthesis in the bank builder** — the docs/39 §5 recipe (dmc pulse
  0→127→0 of width `W` ≈ 0.3–1.5 ms, through the mixer's `tnd_out` formula, then the 90 Hz + 440 Hz
  high-passes and 14 kHz low-pass). No recorded asset exists or will exist; `W` is the one
  calibration constant (T3, resolved).
* **Volumes**: NES 0–15 → the player's volume scale with the ±0.5-unit quantisation recorded in the
  tally (docs/39 §7).
* Deliverable: per-song articulation banks in the docs/12 shape (`spuStart/spuLoop/adsr/unityKey/
  fineTuneCents`) plus WAV/SF2 previews (T10) — the FF7 player should be able to play a rendered
  NES bar with no new playback code.

**Implemented so far (2026-10-10): `core/include/akseq/codec/nes/nes_bank.h` +
`core/src/codec/nes/nes_bank.cpp`, gated by `tests/nes_bank.cpp` (98 checks, 0 failures, zero
warnings).** The synthesis half of the phase is built: the four duty sequences and the 32-step
triangle straight from the APU's own tables, the two frequency laws, the noise placeholder sine,
and the docs/39 §5 kick (TND mixer → 90 Hz + 440 Hz high-passes → 14 kHz low-pass, normalized and
trimmed to its −46 dB floor rather than padded — 7.4 ms and 12 SPU blocks instead of 31 ms). Every
generated cycle *reports* its own tuning correction instead of hiding it, and the gate measures
what an equal-tempered single cycle cannot fix across FF3's own 72-key table: −6.8 cents at the
bottom of the range, −8.0 at C4's octave, −17.3 at keys 84–95 and **−22.75 cents at key 104 (B7)**
— so Phase 3 must apply the period table's own per-note correction above roughly key 84 rather than
trusting one unity key. `buildNesBank` places the voices from a base address with block-aligned
`spuStart`/`spuLoop` and encodes them with the application's own PSX/SPU ADPCM encoder (23–37 dB
measured round trip), so the result uploads through the existing player unchanged. Still open in
this phase: the per-song instrument-set mapping, the WAV/SF2 previews (T10), and the periodic-noise
rows of docs/39 §3.3.

### Phase 3 — Sequence translation
* Apply docs/39 §2–§6 as written: channel→track map; programs per duty/envelope triple; envelopes
  as sequence-level volume events (T6); vibrato/slide/tremolo per the docs/32 §9.1 rows (FF7 target:
  shapes 01/05 with per-note-register depth; FF4 target: the unipolar-up conversion is
  `not_expressible` for exact polarity and says so); loops to `E0/F0/F5` or `0xC8/0xC9` with the
  n+1 normalisation; tempo conversion 1 NES tick = 2 AKAO ticks (docs/39 §1).
* **Noise as flag events** (user design): the noise tracks get their placeholder program plus the
  noise flag — on the AKAO SNES target that is `EC NoiseOn`/`ED NoiseOff` + `DF NoiseFreq`
  (already in the command set, docs/24 §2; `DF`'s operand scale is [U] until the driver's `$DF`
  handler is read). **The FF7 target is native too** — `0xC4`/`0xC5` + `0xAC` NoiseClock, and the
  FF4 mapping (`EC/ED→0xC4/C5`, `DF→0xAC`) already exists in `akao_snes_v1.h`; the clock narrows
  FF3's 14 period codes to the SPU's 5 rates (tallied), and the periodic rows stay the one
  sampled option (docs/39 §3.3, corrected there when the user challenged the earlier "FF7 has no
  noise" claim and was right).
* Every loss lands in the existing tally counters with the magnitude in the reason (docs/39 §7's
  table is the contract).

**Implemented so far (2026-10-10): FF1 lands in the document model.**
`core/include/akseq/codec/nes/nes_hub.h` + `core/src/codec/nes/nes_hub.cpp`, gated by
`tests/nes_hub.cpp` (110 checks, 0 failures, zero warnings). The landing is an
`akseq::codec::akao::Sequence` — the model FF7 already decodes into and re-encodes from — so
commitment (1) holds literally: no bespoke NES structure, and no target opcodes.

* **The one model extension this needed** is `Sequence::driver` (`SourceDriver::Akao | Nes`,
  additive and defaulted, so every existing path is unchanged). An AKAO sequence's `Event::opcode`
  is an AKAO opcode and consumers switch on it; a landed NES event carries the **2A03 source byte**
  (D8's source blob) with the canonical `Category` as its classification, and `driver` is what makes
  that checkable rather than a convention in a comment.
* **Ticks are the master's**: one NES tick = two master ticks (docs/39 §1). A note written as 192
  frames lands as a 384-tick span, `deltaTime == duration` (the NES note sounds its whole written
  span; there is no driver cut to apply), and the pass ends where the frame count says.
* **The trace is not the sequence.** The decoder's event log contains a counted loop's body once per
  play, because the walk really walks it. The landing keeps the first visit to each source offset and
  closes the body with `LoopUntil` whose `operand` is the **normalized** play count (`$Dn` = n+1) and
  whose `target` is the `LoopStart`'s event index; `$D0` becomes `Category::Jump` `LoopForever` onto
  the same index, with `Track::loopPoint`/`loopEnd` set. That is docs/40 §3 item 4's "loops as
  edges" expressed in the model rather than beside it.
* **FF1's per-channel tempo survives**: each track keeps its own `TempoTable` events (the model is
  per track, which is richer than every target — the tally counts the tracks that carried one and
  says a global-tempo target owes the narrowing). Rests resolve their duration through the length
  table in force; `$E0-$EF`/`$F8` land as `Control` events with the source's own pattern and speed;
  `$DC-$DF` keeps the decoder's `key = -1` under an `OctaveBugged` event; `$F0-$F7` (the driver's own
  dead bytes) are transcribed and counted.

FF2 lands through the same shape (also done, 2026-10-10): its tie **extends** the note the decoder
already folded it into, so the tie is counted and not transcribed twice (`NesImportTally::tiesFolded`);
its tempo is a real BPM (`$E0 tt`, BPM = 2·tt) stored on the `TempoBpm` event with the source operand
in `raw`; its instrument (`$F6`) keeps both envelope **addresses** exactly, in the model's own
`operand`/`target` fields; and its loop arms its counter *before* the body, so `LoopStart` lands at the
arming command and the count is the play count directly (FF2 has no n+1 rule — unlike FF1's trailing
`$Dn`, which the decoder normalizes). An absent channel (`$FFFF`) lands as an empty track so the NES
channel → master track map stays 1:1. `tests/nes_hub.cpp` covers both games (169 checks).
FF3 lands through the same shape (also done, 2026-10-10) — and it is the one that exercises the two
model extensions of items 1 and 4: the noise channel lands its notes on the placeholder program with
a **`Control` `NoiseOn`/`NoiseOff` flag carrying the period code** (re-armed whenever the row changes,
which is what the effects lane draws), and the kick channel lands as a **percussion voice**
(`Track::voiceKind`, its notes carrying `key = -1`); `$FB`/`$FC`/`$FD` become nested edge pairs with
the odd-pass break as its own vocabulary, exactly as docs/39 §6.2 describes.
`tests/nes_hub.cpp` covers all three games (236 checks). Remaining: the model→target codec (playback
wiring) with docs/39 §7's tallies, Phase 2's previews, and the Phase 4 oracle.

**Note length lands as LEGATO, and only for a target that has the command (done, 2026-10-11).** The
user's request — *"all 2A03 imports should have legato (not slur) mode enabled if the output driver
supports it ... This will make the NES songs sound a bit more authentic"* — is docs/39 §3.4: a NES note
sounds its whole written span and re-attacks, which is `0xD0 LegatoOn`'s shape and not `0xCC SlurOn`'s
(slur keeps the span by removing the re-attack, and the re-attack is what applies the import's volume
macros). The capability is data — `config::MusicSystemDriver::legatoMode`, true for FF7's VERSION_1_0,
false for the SNES V1 line and for VERSION_3_x — and `NesTargetOptions` defaults to the running driver's
answer, so the importer falls back to `0xCD SlurOff` plus a tally entry rather than emitting an opcode a
driver may not know. The same round found and fixed a **pre-existing layout defect that had been eating
the first event of the first track of every image-less export** (the inserted `0xFE Measure` declared one
operand where the format takes two, so the byte after it was read back as the measure's high operand);
docs/11 §20 records that, and `tests/akao_encode.cpp` now fails on the opcode stream if it returns.

### Phase 4 — Verification (the BPS discipline, T7/T8)
* **Tuning gate**: for each synthesized sample, render one octave and assert the cents error against
  the period law (BPS's `tuning_gate.py` analogue).
* **Render oracle**: for the curated song set, render the imported song through this application and
  render the same bar from an emulated ROM (the NES oracle — the same role Mesen plays for FF4);
  compare note onsets/pitches exactly and spectra loosely. The FF3 kick gate asserts the *model*
  (mixer weights, filter cutoffs, pulse-width bounds of docs/39 §5) — there is no recorded
  reference, by decision.
* **Loop gate**: decode-decode round trip of the loop edges, plus a rendered loop-count assertion
  (the body plays n+1 times for FF1 `$Dn` — the count semantic that already cost this project three
  rounds once before, docs/10 §10.8).
* **Declick gate**: re-keyed voices start silent (T7's ENVX rule) — assert no non-zero sample before
  the first envelope step after a key-on.

### Phase 5 — Editor representation
* Loop regions with count badges + exit arrows from `loops[]`/`loopExits[]` (docs/39 §6.2) — the
  representation the user asked to see in the sequence editor.
* **Effects lanes gain two flags (user requirement): Noise and Pitch Mod.** Noise shows on/off +
  the `DF` frequency value; Pitch Mod shows on/off. Both are first-class events in the master
  format (§3), FF4 sources already carry them (`EC–EF`), NES sources exercise only Noise — and the
  lanes exist for both so FF4 round-tripping and manual editing share one mechanism.
* Per-channel rows labelled with the NES voice (Pulse 1/2, Triangle, Noise, Kick), the instrument
  triple shown per region, tempo shown in NES BPM (docs/38 §2.4's law), and the FF2
  resume-previous-track flag recorded per track.
* The Song Info readout gains an NES driver section (engine bank, song count, tick law) in the same
  shape as its AKAO one.

### Phase 6 — Export (optional, after the player path is proven)
* AKAO SNES V1 emission per docs/39's tables — this reuses the existing FF4→FF7 codec machinery and
  its tallies; the SPC run then verifies on real hardware via the established Mesen headless path.

---

## 3. The master format: one hub, many drivers (decision 3)

**Sequencing decision (2026-10-10): the master format is GROWN, not built — and it does not gate
the import.** This section is the requirements list the import will grow into, not a pre-project.
The hub is the **existing document model** (D8: canonical score + source blob + fidelity map),
which FF7 already decodes into and re-encodes from byte-exactly. Phases 1–3 proceed immediately
against it, under two non-negotiable commitments: (1) the NES decoders land **in the model** —
never a bespoke NES structure, never directly into target-driver opcodes (the FF4→FF7 codec's
direct shape is the thing not to replicate); (2) playback goes model → existing player, and any
target emission is a separate model→target codec with tallies. Every place the model cannot
express an NES fact is a small, gated model extension from the list below, landed when the import
needs it. The master "deliverable" — the consolidation that names and formalizes the schema —
happens **after** FF1/2/3 import works, when two driver families have proven it; on-disk/interchange
serialization is deferred until a second consumer exists.

The user's rule: **no driver-to-driver special cases**. Every source driver imports *into* one
master sequence model; every playback/export driver converts *out of* it — N sources + M targets,
not N×M conversions. This is not a new invention: it is decision **D8**'s document model (canonical
score + original source blob + fidelity map) promoted to the hub, with the existing FF7 decoder and
the FF4→FF7 codec (`akao_snes_v1.cpp`) becoming the first two spokes (FF4's direct codec reroutes
through the hub over time). The FF NES import is the first **non-AKAO source**, which is what
proves the hub — and it is also what forces the master model to grow. The fields FF1–FF3 require
that no current AKAO source exercises:

1. **Voice-kind semantics, and noise as a flag (user design).** A track is `melodic` or a
   **percussion-event** voice (the FF3 kick, whose sound is defined by the synthesis model, not by
   a sample pointer). **Noise is not a track kind** — it is a **flag event** in the sequence
   (`noise on/off` + period code), exactly the shape AKAO SNES V1 already uses (`EC`/`ED`/`DF`,
   docs/24 §2): the noise track keeps a normal (placeholder) program and the flag switches the
   target's generator. The master carries the NES period code so each target maps it natively
   (SNES `DF`) or to the SPU's five rates (FF7 `0xAC` — native, docs/39 §3.3).
2. **Procedural articulations.** An instrument may be *generator id + parameters* (duty index,
   wave table, kick model) rather than a sample reference — the bank builder materializes it per
   target (Phase 2). FF7's articulation record (`spuStart/spuLoop/adsr/unityKey/fineTuneCents`,
   docs/12) remains the *materialized* form; the master keeps the generator so any target can
   materialize its own.
3. **Per-track tempo maps.** FF1's tempo is per channel (docs/36 §2.2/§3) — the master must be
   richer than every target (AKAO's tempo is global); each target that narrows it tallies the
   widening, exactly the docs/32 §6.1 scope-loss pattern.
4. **Loop edges with normalized counts.** `loops[]`/`loopExits[]` (docs/39 §6.2) with counts
   normalized to **plays** (FF1's n+1 rule), the odd-break as an edge kind, and the song-level
   loop separate from intra-track loops. The editor draws from this structure directly.
5. **Period-linear modulator depth.** docs/32's schema grows a `depth_law = period_linear` value
   (with the period context), because FF2/FF3's vibrato is period-linear while FF7's is
   cents-linear (docs/32 §9.1) — the master stores the source law; targets convert per note
   register or tally.
6. **Source envelope programs kept whole.** FF1's 32-entry patterns, FF2's frame tables, FF3's
   ASR + fade-rate (docs/36 §4, docs/37 §3, docs/38 §4) live in the master as first-class data,
   so each target re-derives its own representation (ADSR vs expression fades vs software
   stepping) instead of importing one target's answer baked in. This is D8's fidelity map doing
   its job.
7. **Tick-domain timing with the source tick law attached.** "1 NES tick = 2 AKAO ticks"
   (docs/39 §1) is a *target* conversion, not a master fact — the master stores ticks and the law
   that produced them.
8. **Control flag events for the effects lanes.** `noise` (on/off + period code — item 1) and
   `pitch_mod` (on/off) are first-class sequence events, rendered as **editor effects lanes**
   (Phase 5). FF4's `EC`–`EF` commands are their first native sources (docs/24 §2); the NES
   sources exercise only noise; **the FF7 target is native on both** (`0xC4`–`0xC7`, `0xAC`,
   implemented and tested in the player) — its 90-song music set simply never exercises them
   (docs/08 §8.3: zero noise events, two pitch-mod events), which is why the editor lanes are
   still required: the events become reachable through import and manual editing. The lanes exist
   for both flags so FF4 round-tripping, NES noise, and manual editing share one mechanism.

Two rules keep the hub honest: conversions out of the master publish their tallies with
magnitudes (the existing `dropped_/folded_/clamped_` machinery), and a converted file is never
re-imported as a source — the fidelity map records provenance, so "import → export → import"
can never silently compound losses.

---

## 4. Sources

* BPS study: `C:\bps_engine\snes_engine\spc_driver_architecture.md` (ARAM map, macro VM state,
  GB-freq→SNES-pitch law, GAIN-mode envelopes, smooth ramps, declicking notes),
  `snes_engine\codebase_map.md`, `snes_engine\README.md`, `snes_engine\converted\zelda_instruments.inc`
  (macro bytecode), `C:\bps_engine\noise_map.json` (16×16 noise cell map),
  `C:\bps_engine\gb_exporter\export_project.py` (the WAVE_OCTAVE_DOWN / tuning-gate warnings),
  `C:\bps_engine\mgb_parser.h` (the .mgb model).
* Format knowledge: docs/35, docs/36, docs/37, docs/38, docs/39; repo model: docs/12
  (articulations), docs/24 (AKAO SNES V1), docs/10 §10.8 (loop model), docs/32 §9.1 (modulator
  rows), docs/27 (software-envelope rule), docs/04 (oracle rule), decision D8/D10.
